#!/usr/bin/env python3
"""Random whole programs over every managed type.

Each program builds and rewires a graph of objects with class, array, string,
strbuf and closure fields, so cycles through all of them are common. A model
in this file runs the same statements and predicts the printed result. Every
backend must agree with the model and release everything it allocated.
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
"""


class Node:
    def __init__(self, v: int) -> None:
        self.v = v
        self.next = self
        self.kids = [self, self, self]
        self.name = "node"
        self.text = [""]
        self.cb = lambda x: self.v + x


class Return(Exception):
    pass


class Program:
    """Generates source and runs the model at the same time."""

    def __init__(self, rng: random.Random) -> None:
        self.rng = rng
        self.lines: list[str] = []
        self.fresh = 0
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
            self.emit(1, f"let n{i}: Node = make({value})")
            nodes[f"n{i}"] = Node(value)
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
        kind = rng.randrange(20)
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
    if run.returncode != expect:
        return f"{cell}: returned {run.returncode}, expected {expect}\n{run.stderr[-800:]}"
    if not re.search(r"unreclaimed=0\b", run.stderr):
        return f"{cell}: leaked\n{run.stderr[-800:]}"
    if "Sanitizer" in run.stderr:
        return f"{cell}: sanitizer report\n{run.stderr[-3000:]}"
    return None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("compiler")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--programs", type=int, default=20)
    parser.add_argument("--modes", default="cvm,direct,spill,native")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--output")
    args = parser.parse_args()

    args.compiler = os.path.abspath(args.compiler)
    out = args.output or tempfile.mkdtemp(prefix="casprix_fuzz_")
    os.makedirs(out, exist_ok=True)
    cells = []
    for seed in range(args.seed, args.seed + args.programs):
        source, expect = generate(seed)
        path = os.path.join(out, f"fuzz_{seed}.cpx")
        with open(path, "w", newline="\n") as f:
            f.write(source)
        for mode in args.modes.split(","):
            for level in (0, 2):
                cells.append((args.compiler, path, os.path.join(out, f"fuzz_{seed}_{mode}{level}"),
                              mode, level, expect))
    with ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda c: run_cell(*c), cells))
    unsupported = [r for r in results if isinstance(r, Unsupported)]
    failures = [r for r in results if r and not isinstance(r, Unsupported)]
    if len(unsupported) * 4 > len(cells):
        failures.append(f"{len(unsupported)} of {len(cells)} cells unsupported, too few were tested")
    if failures:
        print(f"{len(failures)} of {len(cells)} cells failed (sources in {out})", file=sys.stderr)
        print("\n".join(failures[:8]), file=sys.stderr)
        return 1
    print(f"program fuzz passed (seeds {args.seed}..{args.seed + args.programs - 1}, "
          f"{len(cells) - len(unsupported)} cells, {len(unsupported)} unsupported)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
