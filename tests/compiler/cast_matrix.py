#!/usr/bin/env python3
"""Every pair of numeric types, converted with `as` at its boundary values.

Each value goes through a function and is also written as a constant, so that the
folding in the compiler and the code of the backend are both compared with the
values computed here. The rules are in docs/CASPRIX_SYNTAX_EBNF.md, 10.1.
"""
import argparse
import math
import os
import struct
import subprocess
import sys

BITS = {"i8": 8, "i16": 16, "i32": 32, "i64": 64, "u8": 8, "u16": 16, "u32": 32, "u64": 64}
FLAGS = {"cvm": ["--execute"], "native": ["--native"], "direct": ["--mir-native-direct"],
         "spill": ["--mir-native-direct"], "legacy": ["--legacy-backend"]}
PER_FUNCTION = 150


def limits(t):
    half = 1 << (BITS[t] - 1)
    return (-half, half - 1) if t[0] == "i" else (0, 2 * half - 1)


def wrap(value, t):
    value &= (1 << BITS[t]) - 1
    return value - (1 << BITS[t]) if value > limits(t)[1] else value


def saturate(value, t):
    low, high = limits(t)
    return 0 if value != value else high if value >= high else low if value <= low else int(value)


def single(value):
    """An integer as f32, rounded once: struct would go through a double."""
    size = abs(value)
    shift = max(0, size.bit_length() - 24)
    kept = size >> shift
    rest = size - (kept << shift)
    half = (1 << shift) >> 1
    if shift and (rest > half or (rest == half and kept & 1)):
        kept += 1
    return math.copysign(math.ldexp(kept, shift), value)


def int_literal(value, t):
    if value >= 0:
        return f"{value}{t}"
    return f"(0{t} - {-value}{t})" if -value <= limits(t)[1] else f"-{-value}{t}"


def int_values(t):
    low, high = limits(t)
    candidates = [low, low + 1, -129, -1, 0, 1, 127, 128, 255, 256, 65535, 65536, 16777217,
                  2**31 - 1, 2**31, 2**32 - 1, 2**53 + 1, 16777217 * 2**36 + 1, high - 1, high]
    return sorted({v for v in candidates if low <= v <= high})


def from_integers(targets):
    functions, prints, expected = [], [], []
    for source in BITS:
        for target in targets:
            functions.append(f"func {source}_{target}(x: {source}) -> {target} {{ return x as {target} }}")
            for v in int_values(source):
                literal = int_literal(v, source)
                back, want = "", 0
                if target in BITS:
                    want = wrap(v, target)
                else:  # printed through an integer, so that every digit counts
                    shown = "i64" if v < 0 else "u64"
                    back = f" as {shown}"
                    want = saturate(single(v) if target == "f32" else float(v), shown)
                prints += [f"print({source}_{target}({literal}){back})",
                           f"print({literal} as {target}{back})"]
                expected += [want, want]
    return functions, prints, expected


def from_floats():
    functions = ["func id(x: f64) -> f64 { return x }"]
    prints, expected = [], []
    texts = ["0.0", "0.5", "0.999", "1.5", "2.5", "126.9", "127.0", "127.5", "128.0", "128.9",
             "255.5", "256.0", "32767.9", "32768.0", "65535.9", "65536.0", "2147483647.0",
             "2147483647.5", "2147483648.0", "4294967295.5", "4294967296.0",
             "9223372036854774784.0", "9223372036854775808.0", "18446744073709549568.0",
             "18446744073709551616.0", "100000000000000000000000000000.0"]
    for source in ("f64", "f32"):
        for target in BITS:
            functions.append(f"func {source}_{target}(x: {source}) -> {target} {{ return x as {target} }}")
            for text in texts + ["-" + t for t in texts]:
                value = float(text)
                literal = text
                if source == "f32":
                    value = struct.unpack("f", struct.pack("f", value))[0]
                    literal += "f32"
                prints += [f"print({source}_{target}({literal}))", f"print({literal} as {target})"]
                expected += [saturate(value, target)] * 2
            for top, value in (("0.0", math.nan), ("1.0", math.inf), ("-1.0", -math.inf)):
                prints.append(f"print({source}_{target}((id({top}) / id(0.0)) as {source}))")
                expected.append(saturate(value, target))
    return functions, prints, expected


def program(functions, prints):
    parts = [prints[i:i + PER_FUNCTION] for i in range(0, len(prints), PER_FUNCTION)]
    lines = list(functions)
    for i, part in enumerate(parts):
        lines += [f"func part{i}() -> void {{"] + [f" {p}" for p in part] + ["}"]
    lines += ["func main() -> int {"] + [f" part{i}()" for i in range(len(parts))] + [" return 0 }"]
    return "\n".join(lines) + "\n"


def check(args, name, level, functions, prints, expected):
    base = os.path.join(args.output, f"{name}_o{level}")
    with open(base + ".cpx", "w", newline="\n") as f:
        f.write(program(functions, prints))
    command = [args.compiler, *FLAGS[args.mode], f"--opt-level={level}"]
    env = dict(os.environ, CASPRIX_DIRECT_SPILL_ALL="1" if args.mode == "spill" else "0")
    if args.mode != "cvm":
        built = subprocess.run(command + ["-o", base, base + ".cpx"], env=env, text=True,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
        if built.returncode:
            return f"{name} O{level}: compile error {built.returncode}\n{built.stdout[-2000:]}"
        command = [base + (".exe" if os.name == "nt" else "")]
    else:
        command.append(base + ".cpx")
    ran = subprocess.run(command, env=env, text=True, capture_output=True, timeout=120)
    got = [line.strip() for line in ran.stdout.splitlines() if line.strip().lstrip("-").isdigit()]
    if ran.returncode or len(got) != len(expected):
        return f"{name} O{level}: exit code {ran.returncode}, {len(got)} of {len(expected)} lines\n{ran.stderr[-2000:]}"
    wrong = [f"  {p}: expected {e}, got {g}" for p, e, g in zip(prints, expected, got) if str(e) != g]
    return f"{name} O{level}: {len(wrong)} wrong\n" + "\n".join(wrong[:20]) if wrong else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compiler")
    parser.add_argument("--mode", choices=FLAGS, required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    args.compiler = os.path.abspath(args.compiler)
    args.output = os.path.abspath(args.output)
    os.makedirs(args.output, exist_ok=True)
    groups = {"integers": from_integers(list(BITS))}
    if args.mode in ("cvm", "native"):  # the others refuse floating-point conversions
        groups.update(to_floats=from_integers(["f32", "f64"]), from_floats=from_floats())
    failures = [f for name, group in groups.items() for level in (0, 2)
                if (f := check(args, name, level, *group))]
    print("\n".join(failures) or f"{sum(len(g[2]) for g in groups.values())} conversions at O0 and O2 passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
