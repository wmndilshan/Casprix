"""Random programs with borrows, against a reference that knows no data flow.

The reference runs a program on every path: both sides of each branch, zero to three
rounds of each loop, and in `try` an exception in each call. On one path it is simple
to say what a variable borrows and whether that is still used later, by looking ahead. A
program is invalid if one path has a conflict. The compiler has to reject exactly those,
with a message about borrows; a crash is no rejection.

With --run-every N, every Nth valid program runs on each backend. All have to give the
same result and to give back every object.
"""
import argparse
import os
import random
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

BORROWERS = ["r", "s", "t"]
OBJECTS = [("a",), ("b",), ("h", "k"), ("h", "j")]
MAX_PATHS = 3000

PROLOGUE = """class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H(v: int) { this.k = new K(v)
 this.j = new K(v + 1) } }
func mix(a: int, b: int) -> int { return (a * 31 + b + 7) % 10007 }
func shared(p: &K, q: &K) -> int { return p.v * 3 + q.v }
func exclusive(p: &mut K, q: &K) -> int { p.v = p.v + q.v
 return p.v }
func fail(x: int) -> int { if x % 3 == 1 { throw new K(x % 50) }
 return x }
func run(seed: int) -> int {
 mut x: int = seed
 mut a: K = new K(1)
 mut b: K = new K(2)
 mut h: H = new H(3)
 mut r: K = new K(4)
 mut s: K = new K(5)
 mut t: K = new K(6)
"""
EPILOGUE = """
 return x % 251 }
func main() -> int { mut z: int = 0
 for q in 0..6 { z = mix(z, run(q + 1)) }
 print(z)
 return z % 200 }
"""


def make_block(rng, size, depth=0, in_loop=False, in_try=False, inner_names=()):
    block = []
    # What ends before its borrowers is worth a borrow more often than the rest.
    objects = OBJECTS + [(name,) for name in inner_names] * 3
    owned = OBJECTS + [(name,) for name in inner_names if name[0] == "l"]
    for _ in range(size):
        p = rng.random()
        inner = lambda low, high, loop=in_loop, guarded=in_try, names=(): make_block(
            rng, rng.randint(low, high), depth + 1, loop, guarded, inner_names + names)
        if p < 0.30:
            block.append(("borrow", rng.choice(BORROWERS), rng.choice(objects), rng.random() < 0.35))
        elif p < 0.36:
            to, of = rng.sample(BORROWERS, 2)
            block.append(("borrow", to, (of,), rng.random() < 0.4))
        elif p < 0.42:
            block.append(("copy", *rng.sample(BORROWERS, 2)))
        elif p < 0.47:
            block.append(("own", rng.choice(BORROWERS)))
        elif p < 0.62:
            block.append(("use", rng.choice(BORROWERS)))
        elif p < 0.66:
            block.append(("change", rng.choice(BORROWERS)))
        elif p < 0.74:
            block.append(("replace", rng.choice(owned + [("h",)])))
        elif p < 0.78:
            block.append(("write", rng.choice(objects)))
        elif p < 0.82:
            block.append(("read", rng.choice(objects)))
        elif p < 0.85:
            block.append(("call", rng.choice(objects), rng.random() < 0.5, rng.choice(objects)))
        elif depth < 3 and p < 0.89:
            block.append(("if", inner(1, 3), inner(0, 3)))
        elif depth < 3 and p < 0.92:
            block.append(("local", inner(2, 4, names=(f"l{depth}",)), f"l{depth}"))
        elif depth < 2 and p < 0.935:
            block.append(("loop", inner(1, 4, loop=True), None))
        elif depth < 2 and p < 0.96:
            block.append(("each", inner(3, 5, loop=True, names=(f"e{depth}",)), f"e{depth}"))
        elif depth < 2 and not in_try and p < 0.98:
            block.append(("try", inner(1, 3, guarded=True), inner(0, 3)))
        elif in_try:
            block.append(("fail",))
        elif in_loop:
            block.append((rng.choice(["break", "continue"]),))
            break
        elif p > 0.99:
            block.append(("return",))
            break
    return block


# ── Paths ───────────────────────────────────────────────────────────────

class Leave(Exception):
    pass


class TooManyPaths(Exception):
    pass


def paths(program):
    """The steps of every path. A path is given by its decisions; each new one that is met
    on the way puts its alternatives on the list."""
    found, waiting = [], [[]]
    while waiting:
        decisions = waiting.pop()
        steps, made = [], 0

        def decide(choices):
            nonlocal made
            if made == len(decisions):
                waiting.extend(decisions + [other] for other in range(1, choices))
                decisions.append(0)
            made += 1
            return decisions[made - 1]

        def scope(block, guarded, name):
            """`name` is a variable of the block, and gone after it, however it is left."""
            try:
                walk(block, guarded)
            finally:
                if name:
                    steps.append(("end", (name,)))

        def walk(block, guarded):
            for step in block:
                kind = step[0]
                if kind == "if":
                    walk(step[1] if decide(2) else step[2], guarded)
                elif kind == "local":
                    if decide(2):
                        if guarded and decide(2):
                            raise Leave("fail")
                        scope(step[1], guarded, step[2])
                elif kind in ("loop", "each"):
                    if kind == "each" and guarded and decide(2):
                        raise Leave("fail")
                    for _ in range(decide(4)):
                        try:
                            scope(step[1], guarded, step[2])
                        except Leave as leave:
                            if leave.args[0] == "break":
                                break
                            if leave.args[0] != "continue":
                                raise
                elif kind == "try":
                    try:
                        walk(step[1], True)
                    except Leave as leave:
                        if leave.args[0] != "fail":
                            raise
                        walk(step[2], guarded)
                elif kind in ("break", "continue", "return"):
                    raise Leave(kind)
                else:
                    # An object is made before it is assigned; other calls come last.
                    if guarded and kind in ("own", "replace") and decide(2):
                        raise Leave("fail")
                    steps.append(step)
                    if guarded and kind in ("use", "read", "call", "fail") and decide(2):
                        raise Leave("fail")

        try:
            walk(program, False)
        except Leave:
            pass
        found.append(steps)
        if len(found) > MAX_PATHS:
            raise TooManyPaths
    return found


def used_later(steps, variable):
    """Whether the value that `variable` has before `steps` is used, by it or a copy."""
    names = {variable}
    for step in steps:
        kind = step[0]
        if kind in ("use", "change") and step[1] in names:
            return True
        if kind == "borrow" or kind == "copy":
            source = step[2][0] if kind == "borrow" else step[2]
            if source in names:
                # To lend something exclusively, one has to have it.
                if kind == "borrow" and step[3]:
                    return True
                names.add(step[1])
            else:
                names.discard(step[1])
        elif kind == "own":
            names.discard(step[1])
        if not names:
            return False
    return False


def overlap(one, other):
    return all(x == y for x, y in zip(one, other))


def has_conflict(steps):
    """`held` has the loans (exclusive, place) of each variable; none means it owns."""
    held = {name: frozenset() for name in BORROWERS}
    for i, step in enumerate(steps):
        kind, rest = step[0], steps[i + 1:]
        target = step[1] if kind in ("borrow", "copy", "own") else None

        def lent(place, exclusively):
            """Is `place` lent, by something that is still used? Reading it is no conflict
            with a shared loan. The old value of the target is not used any more."""
            for name in BORROWERS:
                loans = [l for l in held[name] if overlap(l[1], place) and (l[0] or exclusively)]
                if loans and (used_later(rest, name) if name != target else False):
                    return True
            return False

        if kind == "borrow":
            _, _, place, exclusive = step
            source = held.get(place[0], frozenset())
            if lent(place, exclusive):
                return True
            if exclusive and any(not loan[0] for loan in source):
                return True
            value = source | {(exclusive, place)}
        elif kind == "copy":
            value = held[step[2]]
            if lent((step[2],), False):
                return True
            if any(loan[0] for loan in value):
                if used_later(rest, target) and lent((step[2],), True):
                    return True
                value = value | {(True, (step[2],))}
        elif kind == "own":
            value = frozenset()
        elif kind == "use" and lent((step[1],), False):
            return True
        elif kind == "change" and (any(not loan[0] for loan in held[step[1]]) or
                                   lent((step[1], "v"), True)):
            return True
        elif kind in ("replace", "end") and lent(step[1], True):
            return True
        elif kind == "write" and lent(step[1] + ("v",), True):
            return True
        elif kind == "read" and lent(step[1] + ("v",), False):
            return True
        elif kind == "call":
            _, first, exclusive, second = step
            if lent(first, exclusive) or lent(second, False) or (exclusive and overlap(first, second)):
                return True
        if target:
            # If the target owns its object, a borrow of it is one of what goes away now.
            if not held[target]:
                if lent((target,), True):
                    return True
                if any(loan[1][0] == target for loan in value) and used_later(rest, target):
                    return True
            for name in BORROWERS:
                held[name] = frozenset(loan for loan in held[name] if loan[1][0] != target)
            held[target] = frozenset(loan for loan in value if loan[1][0] != target)
    return False


# ── Source ──────────────────────────────────────────────────────────────

def source_of(program):
    lines, count = [], 0

    def write(block, indent):
        nonlocal count
        pad = " " * indent
        for step in block:
            kind = step[0]
            if kind == "borrow":
                text = f"{step[1]} = {'&mut ' if step[3] else '&'}{'.'.join(step[2])}"
            elif kind == "copy":
                text = f"{step[1]} = {step[2]}"
            elif kind == "own":
                text = f"{step[1]} = new K(7)"
            elif kind == "use":
                text = f"x = mix(x, {step[1]}.v)"
            elif kind == "change":
                text = f"{step[1]}.v = x % 100"
            elif kind == "replace":
                text = f"{'.'.join(step[1])} = new {'H' if step[1] == ('h',) else 'K'}(x % 50)"
            elif kind == "write":
                text = f"{'.'.join(step[1])}.v = x % 90"
            elif kind == "read":
                text = f"x = mix(x, {'.'.join(step[1])}.v)"
            elif kind == "call":
                text = (f"x = mix(x, {'exclusive(&mut ' if step[2] else 'shared(&'}"
                        f"{'.'.join(step[1])}, &{'.'.join(step[3])}))")
            elif kind == "fail":
                text = "x = fail(x)"
            elif kind == "return":
                text = "return x"
            elif kind in ("break", "continue"):
                text = kind
            else:
                count += 1
                head = {"if": f"if x % {count % 5 + 2} == 1", "loop": f"for n{count} in 0..(x % 4)",
                        "local": f"if x % {count % 3 + 2} == 1", "try": "try",
                        "each": f"for {step[2]} in [new K(x % 40), new K(8)]"}[kind]
                lines.append(f"{pad}{head} {{")
                if kind == "local":
                    lines.append(f"{pad} mut {step[2]}: K = new K(x % 30)")
                write(step[1], indent + 1)
                if kind in ("if", "try"):
                    lines.append(pad + ("} else {" if kind == "if" else f"}} catch (e{count}: K) {{"))
                    write(step[2], indent + 1)
                text = "}"
            lines.append(pad + text)

    write(program, 1)
    return PROLOGUE + "\n".join(lines) + EPILOGUE


# ── Checking ────────────────────────────────────────────────────────────

def execute(command):
    env = dict(os.environ, CASPRIX_NATIVE_ARC_STATS="1", CASPRIX_CVM_ARC_STATS="1")
    done = subprocess.run(command, capture_output=True, env=env, timeout=120)
    return done.returncode, (done.stdout + done.stderr).decode("utf8", "replace")


def run_everywhere(compiler, path):
    """Returns what is wrong, or None."""
    results = set()
    for number, mode in enumerate((
            ["--execute"], ["--execute", "--safe-mode", "--opt-level=2"],
            ["--native", "--opt-level=0"], ["--native", "--opt-level=2"],
            ["--mir-native-direct", "--opt-level=0"], ["--mir-native-direct", "--opt-level=2"])):
        if mode[0] == "--execute":
            code, text = execute([compiler, *mode, path])
        else:
            binary = f"{path[:-4]}_{number}"
            code, text = execute([compiler, *mode, "-o", binary, path])
            if code != 0:
                return f"{mode}: does not compile\n{text}"
            binary += ".exe" if os.name == "nt" else ""
            code, text = execute([binary])
            os.remove(binary)
        printed = re.search(r"^(\d+)\s*$", text, re.M)
        if not printed or "Sanitizer" in text or "runtime error" in text:
            return f"{mode}: exit code {code}\n{text}"
        if not re.search(r"unreclaimed=0\b", text):
            return f"{mode}: objects are left\n{text}"
        results.add((code, printed[1]))
    return None if len(results) == 1 else f"results differ: {results}"


def check(options, number):
    """Returns (what happened, details of a failure or None)."""
    rng = random.Random(f"{options.seed}:{number}")
    program = make_block(rng, rng.randint(4, 10))
    try:
        invalid = any(has_conflict(path) for path in paths(program))
    except TooManyPaths:
        return "skipped", None
    path = os.path.join(options.output, f"borrow_{options.seed}_{number}.cpx")
    with open(path, "w", encoding="utf8", newline="\n") as file:
        file.write(source_of(program))
    code, text = execute([options.compiler, "--check-only", "--safe-mode", path])
    wrong = None
    if code not in (0, 65) or (code == 65 and "borrow" not in text):
        wrong = f"exit code {code}\n{text}"
    elif "[BORROW]" in text:
        wrong = f"only MIR is rejected\n{text}"
    elif invalid and code == 0:
        wrong = "invalid, but accepted"
    elif not invalid and code == 65:
        wrong = f"valid, but rejected\n{text}"
    elif not invalid and options.run_every and number % options.run_every == 0:
        wrong = run_everywhere(options.compiler, path)
        if not wrong:
            os.remove(path)
            return "ran", None
    if wrong:
        return "wrong", f"{path}: {wrong}"
    os.remove(path)
    return "invalid" if invalid else "valid", None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compiler")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--programs", type=int, default=300)
    parser.add_argument("--run-every", type=int, default=0)
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--output", required=True)
    options = parser.parse_args()
    options.compiler = os.path.abspath(options.compiler)
    options.output = os.path.abspath(options.output)
    os.makedirs(options.output, exist_ok=True)
    counts = {}
    with ThreadPoolExecutor(options.jobs) as pool:
        for what, details in pool.map(lambda n: check(options, n), range(options.programs)):
            counts[what] = counts.get(what, 0) + 1
            if details:
                print(details)
    print(f"seed {options.seed}:", ", ".join(f"{n} {what}" for what, n in sorted(counts.items())))
    return 1 if "wrong" in counts or not counts.get("valid") or not counts.get("invalid") else 0


if __name__ == "__main__":
    sys.exit(main())
