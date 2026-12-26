#!/usr/bin/env python3
"""Random whole programs over every managed type.

Each program builds and rewires a graph of objects with class, array, string,
strbuf and closure fields, so cycles through all of them are common. The objects
belong to three classes that override each other's methods, module variables
keep some of them alive between functions, and temporaries are used in place of
variables. A model in this file runs the same statements and predicts the
result. Every backend must agree with the model and release everything it
allocated.

With --invalid, each program also gets one ownership or typing mistake, and the
compiler must name it.
"""

from __future__ import annotations

import argparse
import os
import random
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

PRELUDE = """class Node {
    mut v: int
    mut next: Node
    mut kids: Array<Node>
    mut name: string
    mut text: strbuf
    mut cb: lambda(int) -> int
    func score(x: int) -> int {
        return this.v + x
    }
    func pick(other: Node) -> Node {
        return this.next
    }
    func handler() -> lambda(int) -> int {
        return |x: int| => this.score(x) % 997
    }
    static func of(v: int) -> Node {
        return make(v)
    }
}
class Leaf extends Node {
    mut w: int
    mut extra: Node
    func score(x: int) -> int {
        return super.score(x) + this.w
    }
    func pick(other: Node) -> Node {
        this.extra = other
        return super.pick(other)
    }
}
class Deep extends Leaf {
    func score(x: int) -> int {
        return (super.score(x) * 2 + this.extra.v) % 997
    }
    func handler() -> lambda(int) -> int {
        let inner = super.handler()
        return |x: int| => (inner(x) + this.w) % 997
    }
}
func plus_two(x: int) -> int {
    return x + 2
}
func make(v: int) -> Node {
    let n: Node = new Node()
    n.v = v
    n.next = n
    n.kids = [n, n, n]
    n.name = "n" + "ode"
    n.text = strbuf_new()
    n.cb = |x: int| => n.v + x
    return n
}
func fill(n: Leaf, v: int, other: Node) -> Node {
    n.v = v
    n.w = v + 1
    n.next = other
    n.extra = n
    n.kids = [other, n, n]
    n.name = "node"
    n.text = strbuf_new()
    n.cb = n.handler()
    return n
}
func make_leaf(v: int, other: Node) -> Node {
    return fill(new Leaf(), v, other)
}
func make_deep(v: int, other: Node) -> Node {
    return fill(new Deep(), v, other)
}
func pair(a: Node, b: Node) -> Array<Node> {
    return [a, b]
}
func relink(a: Node, b: Node) -> Node {
    let old: Node = a.next
    a.next = b
    b.kids[1] = old
    return old
}
func call(f: lambda(int) -> int, x: int) -> int {
    return f(x)
}
func total(xs: Array<Node>) -> int {
    mut t: int = 0
    for x in xs {
        t = t + x.v
    }
    return t
}
mut root: Node = make(7)
mut tick: int = 3
mut shelf: Array<Node> = [root, make_leaf(8, root), make_deep(9, root)]
"""


class Node:
    def __init__(self, v: int) -> None:
        self.v = v
        self.next = self
        self.kids = [self, self, self]
        self.name = "node"
        self.text = [""]
        self.cb = lambda x: self.v + x

    def score(self, x: int) -> int:
        return self.v + x

    def pick(self, other: Node) -> Node:
        return self.next

    def handler(self):
        return lambda x: self.score(x) % 997


class Leaf(Node):
    def __init__(self, v: int, other: Node) -> None:
        super().__init__(v)
        self.w = v + 1
        self.next = other
        self.extra: Node = self
        self.kids = [other, self, self]
        self.cb = self.handler()

    def score(self, x: int) -> int:
        return super().score(x) + self.w

    def pick(self, other: Node) -> Node:
        self.extra = other
        return super().pick(other)


class Deep(Leaf):
    def score(self, x: int) -> int:
        return (super().score(x) * 2 + self.extra.v) % 997

    def handler(self):
        inner = super().handler()
        return lambda x: (inner(x) + self.w) % 997


class Return(Exception):
    pass


class Program:
    """Generates source and runs the model at the same time."""

    def __init__(self, rng: random.Random) -> None:
        self.rng = rng
        self.lines: list[str] = []
        self.fresh = 0
        self.root = Node(7)
        self.tick = 3
        self.shelf = [self.root, Leaf(8, self.root), Deep(9, self.root)]
        self.functions = [self.function(i) for i in range(rng.randint(2, 4))]

    def emit(self, depth: int, text: str) -> None:
        self.lines.append("    " * depth + text)

    def function(self, index: int) -> tuple[str, int]:
        self.emit(0, f"func f{index}() -> int {{")
        self.emit(1, "mut t: int = 1")
        self.t = 1
        nodes: dict[str, Node] = {}
        for i in range(self.rng.randint(2, 4)):
            value = self.rng.randint(1, 50)
            shape = self.rng.randrange(3)
            if shape == 0 or not nodes:
                self.emit(1, f"let n{i}: Node = make({value})")
                nodes[f"n{i}"] = Node(value)
            else:
                other = self.rng.choice(sorted(nodes))
                maker, cls = (("make_leaf", Leaf), ("make_deep", Deep))[shape - 1]
                self.emit(1, f"let n{i}: Node = {maker}({value}, {other})")
                nodes[f"n{i}"] = cls(value, nodes[other])
        try:
            for _ in range(self.rng.randint(6, 22)):
                self.statement(1, nodes)
            self.emit(1, "return t")
        except Return:
            self.emit(1, "return 0")
        self.emit(0, "}")
        return f"f{index}", self.t

    def add(self, depth: int, text: str, value: int) -> None:
        self.emit(depth, f"t = (t + {text}) % 100003")
        self.t = (self.t + value) % 100003

    def path(self, nodes: dict[str, Node]) -> tuple[str, Node]:
        at = self.rng.randrange(12)
        if at == 0:
            name, node = "root", self.root
        elif at == 1:
            i = self.rng.randrange(3)
            name, node = f"shelf[{i}]", self.shelf[i]
        else:
            name = self.rng.choice(sorted(nodes))
            node = nodes[name]
        for _ in range(self.rng.choice((0, 0, 1, 2))):
            if self.rng.random() < 0.5:
                name, node = f"{name}.next", node.next
            else:
                i = self.rng.randrange(3)
                name, node = f"{name}.kids[{i}]", node.kids[i]
        return name, node

    def statement(self, d: int, nodes: dict[str, Node]) -> None:
        rng = self.rng
        a, na = self.path(nodes)
        b, nb = self.path(nodes)
        local = rng.choice(sorted(nodes))
        k = rng.randint(1, 9)
        self.fresh += 1
        new = f"x{self.fresh}"
        kind = rng.randrange(32)
        if kind == 0:
            self.emit(d, f"{a}.next = {b}")
            na.next = nb
        elif kind == 1:
            i = rng.randrange(3)
            self.emit(d, f"{a}.kids[{i}] = {b}")
            na.kids[i] = nb
        elif kind == 2:
            self.emit(d, f"{a}.kids = [{b}, {local}, make({k})]")
            na.kids = [nb, nodes[local], Node(k)]
        elif kind == 3:
            self.emit(d, f"{a}.cb = |x: int| => {local}.v * {k} + x")
            captured = nodes[local]
            na.cb = lambda x, n=captured, m=k: n.v * m + x
        elif kind == 4:
            self.emit(d, f"{a}.cb = {b}.cb")
            na.cb = nb.cb
        elif kind == 5:
            self.emit(d, f"{a}.cb = plus_two")
            na.cb = lambda x: x + 2
        elif kind == 6:
            inner = nodes[local]
            self.emit(d, f"let {new} = {b}.cb")
            self.emit(d, f"{a}.cb = |x: int| => ({new}(x) + {local}.v) % 997")
            old = nb.cb
            na.cb = lambda x, f=old, n=inner: (f(x) + n.v) % 997
        elif kind == 7:
            self.add(d, f"{a}.cb({k})", self.call(na.cb, k))
        elif kind == 8:
            self.add(d, f"call({a}.cb, {k})", self.call(na.cb, k))
        elif kind == 9:
            self.add(d, f"total({a}.kids)", sum(n.v for n in na.kids))
        elif kind == 10:
            self.emit(d, f"let {new}: Node = relink({a}, {b})")
            old = na.next
            na.next = nb
            nb.kids[1] = old
            if d == 1:
                nodes[new] = old
        elif kind == 11:
            self.emit(d, f"relink({a}, {b})")
            old = na.next
            na.next = nb
            nb.kids[1] = old
        elif kind == 12 and len(na.name) < 40:
            self.emit(d, f"{a}.name = {b}.name + \"{'z' * k}\"")
            na.name = nb.name + "z" * k
        elif kind == 13:
            self.emit(d, f"if ({a}.name == {b}.name && {a}.v <= {b}.v) {{")
            self.add_if(d + 1, na.name == nb.name and na.v <= nb.v, k)
            self.emit(d, "}")
        elif kind == 14:
            self.emit(d, f"{a}.text.append({b}.name)")
            na.text[0] += nb.name
            self.emit(d, f"if ({a}.text.len() == {len(na.text[0])}) {{")
            self.add_if(d + 1, True, k)
            self.emit(d, "}")
        elif kind == 15:
            self.emit(d, f"{a}.text = {b}.text")
            na.text = nb.text
        elif kind == 16:
            self.emit(d, f"{a}.v = ({b}.v + {k}) % 53")
            na.v = (nb.v + k) % 53
        elif kind == 17 and d == 1:
            count = rng.randint(1, 3)
            stop = rng.random() < 0.3
            self.emit(d, f"for step{self.fresh} in 0..{count} {{")
            i = f"step{self.fresh}"
            self.emit(d + 1, f"let {new}: Node = make({k} + {i})")
            self.emit(d + 1, f"{new}.next = {local}")
            self.emit(d + 1, f"{local}.kids[2] = {new}")
            self.emit(d + 1, f"t = (t + {new}.cb({i})) % 100003")
            if stop:
                self.emit(d + 1, f"if ({i} == 1) {{")
                self.emit(d + 2, "break")
                self.emit(d + 1, "}")
            self.emit(d, "}")
            for step in range(count):
                node = Node(k + step)
                node.next = nodes[local]
                nodes[local].kids[2] = node
                self.t = (self.t + node.v + step) % 100003
                if stop and step == 1:
                    break
        elif kind == 18 and d == 1 and rng.random() < 0.3:
            taken = na.v > nb.v
            self.emit(d, f"if ({a}.v > {b}.v) {{")
            self.emit(d + 1, f"let {new}: Node = make({k})")
            self.emit(d + 1, f"{new}.next = {local}")
            self.emit(d + 1, "return t")
            self.emit(d, "}")
            if taken:
                raise Return()
        elif kind == 19 and d == 1:
            self.emit(d, f"mut {new}: Node = {a}")
            self.emit(d, f"{new} = {b}")
            self.emit(d, f"let y{self.fresh}: Node = move {new}")
            self.emit(d, f"{new} = make({k})")
            nodes[f"y{self.fresh}"] = nb
            self.add(d, f"{new}.v", k)
        elif kind == 20:
            self.add(d, f"{a}.score({k})", na.score(k))
        elif kind == 21:
            self.emit(d, f"let {new}: Node = {a}.pick({b})")
            picked = na.pick(nb)
            if d == 1:
                nodes[new] = picked
        elif kind == 22:
            self.emit(d, f"{a}.cb = {b}.handler()")
            na.cb = nb.handler()
        elif kind == 23:
            self.emit(d, f"root = {a}")
            self.root = na
        elif kind == 24:
            i = rng.randrange(3)
            self.emit(d, f"shelf[{i}] = {a}")
            self.shelf[i] = na
        elif kind == 25 and d == 1:
            how = rng.randrange(3)
            if how == 0:
                self.emit(d, f"let {new}: Node = move root")
                nodes[new] = self.root
            elif how == 1:
                self.emit(d, "drop(root)")
            self.emit(d, f"root = make_deep({k}, {local})")
            self.root = Deep(k, nodes[local])
        elif kind == 26:
            self.emit(d, f"tick = (tick * 3 + {a}.v) % 101")
            self.tick = (self.tick * 3 + na.v) % 101
            self.add(d, "tick", self.tick)
        elif kind == 27:
            # A module variable is not captured: the closure sees later values.
            self.emit(d, f"{a}.cb = |x: int| => (root.v + tick + x) % 997")
            na.cb = lambda x: (self.root.v + self.tick + x) % 997
        elif kind == 28:
            self.add(d, f"make_deep({k}, {a}).score({k})", Deep(k, na).score(k))
            self.add(d, f"make_leaf({k}, {a}).next.v", na.v)
        elif kind == 29:
            self.emit(d, f"pair({a}, {b})[{k % 2}] = {local}")
            self.emit(d, f"make_leaf({k}, {a}).next = {b}")
            self.add(d, f"pair({a}, {b})[{k % 2}].score({k})", (na, nb)[k % 2].score(k))
        elif kind == 30:
            self.add(d, f"total(pair({a}, make({k})))", na.v + k)
        elif kind == 31:
            self.add(d, f"Deep.of({k}).cb({k})", k + k)

    def add_if(self, d: int, taken: bool, k: int) -> None:
        self.emit(d, f"t = (t + {k}) % 100003")
        if taken:
            self.t = (self.t + k) % 100003

    @staticmethod
    def call(f, x: int) -> int:
        return f(x)

    def source(self) -> tuple[str, int]:
        calls = " + ".join(f"{name}()" for name, _ in self.functions)
        # The exit status only carries a byte, and values below 128 are safe
        # on every platform.
        main = f"func main() -> int {{\n    let sum: int = {calls}\n    return sum % 101\n}}\n"
        return PRELUDE + "\n".join(self.lines) + "\n" + main, sum(v for _, v in self.functions) % 101


# Mistakes for --invalid: declarations for the end of the file, statements for
# the end of a function, and what the compiler has to say.
MISTAKES = (
    ("", "let gone: Node = move n0\n    t = t + n0.v", r"moved"),
    ("", "drop(n0)\n    t = t + n0.v", r"moved|dropped"),
    ("", "if (t > 5) {\n        let gone: Node = move n0\n    }\n    t = t + n0.score(1)", r"moved"),
    ("func bad(xs: Array<Node>) -> [Node] {\n    return xs[0..2]\n}\n", "", r"Cannot return slice"),
    ("func bad(a: &Node) -> Node {\n    return a\n}\n", "", r"Cannot return borrowed parameter"),
    ("class Bad extends Deep {\n    func score(x: string) -> int {\n        return 0\n    }\n}\n", "",
     r"must have the same type"),
    ("class Bad extends Deep {\n    func pick(other: &Node) -> Node {\n        return this.next\n    }\n}\n", "",
     r"must have the same ownership"),
    ("", "n0.missing(1)", r"not found"),
    ("", "let wrong: Leaf = n0", r"Expected 'Leaf', got 'Node'"),
)


def spoil(source: str, seed: int) -> tuple[str, str]:
    declaration, statement, message = MISTAKES[seed % len(MISTAKES)]
    if statement:
        end = source.index("\n}\n", source.index("func f0()"))
        end = source.rindex("\n", 0, end)
        source = source[:end] + "\n    " + statement + source[end:]
    return source + declaration, message


def generate(seed: int) -> tuple[str, int]:
    # A chain of closures can reach itself; the model then recurses forever.
    # Such a program is not a valid test, so take the next one.
    rng = random.Random(seed)
    while True:
        try:
            return Program(rng).source()
        except RecursionError:
            continue


class Unsupported(str):
    """A cell the backend refuses to compile: neither a pass nor a failure."""


def judge(returncode: int, stderr: str, expect: int) -> str | None:
    if returncode != expect:
        return f"returned {returncode}, expected {expect}\n{stderr[-800:]}"
    if "Sanitizer" in stderr:
        return f"sanitizer report\n{stderr[-3000:]}"
    if not re.search(r"unreclaimed=0\b", stderr):
        return f"leaked\n{stderr[-800:]}"
    return None


def check_judge() -> None:
    """The judge must notice each kind of wrong observation."""
    good = "arc: unreclaimed=0\n"
    assert judge(5, good, 5) is None
    for returncode, stderr in ((6, good), (5, "arc: unreclaimed=1\n"), (5, "arc: unreclaimed=01\n"),
                               (5, ""), (5, good + "ERROR: AddressSanitizer: heap-use-after-free"),
                               (-11, good), (70, good)):
        assert judge(returncode, stderr, 5), (returncode, stderr)


def run_invalid(compiler: str, path: str, message: str) -> str | None:
    name = os.path.basename(path)
    try:
        run = subprocess.run([compiler, "--check-only", path], capture_output=True, text=True,
                             errors="replace", timeout=60)
    except subprocess.TimeoutExpired:
        return f"{name}: timed out"
    if run.returncode != 65 or not re.search(message, run.stdout + run.stderr):
        return (f"{name}: expected exit 65 and '{message}', got {run.returncode}\n"
                f"{(run.stdout + run.stderr)[-800:]}")
    return None


def run_cell(compiler: str, path: str, base: str, mode: str, level: int, expect: int) -> str | None:
    env = dict(os.environ, CASPRIX_CVM_ARC_STATS="1", CASPRIX_NATIVE_ARC_STATS="1",
               CASPRIX_DIRECT_SPILL_ALL="1" if mode == "spill" else "0")
    cell = f"{os.path.basename(path)} {mode} O{level}"
    try:
        if mode == "cvm":
            command = [compiler, "--execute", f"--opt-level={level}", path]
        else:
            flag = "--native" if mode == "native" else "--mir-native-direct"
            build = subprocess.run([compiler, flag, f"--opt-level={level}", "-o", base, path],
                                   capture_output=True, text=True, errors="replace",
                                   env=env, timeout=180)
            output = build.stdout + build.stderr
            if mode == "spill" and "exceeds the 4080-byte guard-page limit" in output:
                return Unsupported(cell)
            if build.returncode != 0:
                return f"{cell}: compile failed\n{output[-800:]}"
            command = [base + (".exe" if os.name == "nt" else "")]
        run = subprocess.run(command, capture_output=True, text=True, errors="replace",
                             env=env, timeout=60)
    except subprocess.TimeoutExpired:
        return f"{cell}: timed out"
    problem = judge(run.returncode, run.stderr, expect)
    return f"{cell}: {problem}" if problem else None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("compiler")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--programs", type=int, default=20)
    parser.add_argument("--modes", default="cvm,direct,spill,native")
    parser.add_argument("--invalid", action="store_true",
                        help="also check that a spoiled copy of each program is rejected")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--output")
    args = parser.parse_args()
    check_judge()

    args.compiler = os.path.abspath(args.compiler)
    out = args.output or tempfile.mkdtemp(prefix="casprix_fuzz_")
    os.makedirs(out, exist_ok=True)
    cells = []
    invalid = []
    for seed in range(args.seed, args.seed + args.programs):
        source, expect = generate(seed)
        path = os.path.join(out, f"fuzz_{seed}.cpx")
        with open(path, "w", newline="\n") as f:
            f.write(source)
        if args.invalid:
            source, message = spoil(source, seed)
            path_bad = os.path.join(out, f"bad_{seed}.cpx")
            with open(path_bad, "w", newline="\n") as f:
                f.write(source)
            invalid.append((args.compiler, path_bad, message))
        for mode in args.modes.split(","):
            for level in (0, 2):
                cells.append((args.compiler, path, os.path.join(out, f"fuzz_{seed}_{mode}{level}"),
                              mode, level, expect))
    with ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda c: run_cell(*c), cells))
        accepted = [r for r in pool.map(lambda c: run_invalid(*c), invalid) if r]
    unsupported = [r for r in results if isinstance(r, Unsupported)]
    failures = [r for r in results if r and not isinstance(r, Unsupported)]
    passed = len(cells) - len(unsupported) - len(failures)
    print(f"seeds {args.seed}..{args.seed + args.programs - 1}: {args.programs} programs, "
          f"{len(cells)} cells, {passed} passed, {len(unsupported)} unsupported, "
          f"{len(failures)} failed; {len(invalid)} invalid programs, "
          f"{len(invalid) - len(accepted)} rejected, {len(accepted)} wrongly handled")
    failures += accepted
    if len(unsupported) * 4 > len(cells):
        failures.append(f"{len(unsupported)} of {len(cells)} cells unsupported, too few were tested")
    if failures:
        print(f"program fuzz failed (sources in {out})", file=sys.stderr)
        print("\n".join(failures[:8]), file=sys.stderr)
        return 1
    print("program fuzz passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
