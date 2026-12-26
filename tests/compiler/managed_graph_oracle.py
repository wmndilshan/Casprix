#!/usr/bin/env python3
"""Independent managed-object graph oracle.

Reachability is computed from external roots and managed edges. The oracle
does not implement Bacon-Rajan trial deletion. A runtime trace is accepted
only when every object that the graph says is unreachable is destroyed
exactly once and every reachable object remains live.
"""

from __future__ import annotations

import argparse
import json
import sys
from collections import defaultdict


class Graph:
    def __init__(self) -> None:
        self.objects: set[str] = set()
        self.roots: dict[str, str] = {}
        self.edges: dict[str, dict[str, str | None]] = defaultdict(dict)
        self.destroyed: dict[str, int] = defaultdict(int)

    def allocate(self, name: str) -> None:
        if name in self.objects:
            raise ValueError(f"duplicate allocate {name}")
        self.objects.add(name)

    def add_root(self, root: str, obj: str) -> None:
        if obj not in self.objects:
            raise ValueError(f"root {root} refers to missing object {obj}")
        self.roots[root] = obj

    def remove_root(self, root: str) -> None:
        self.roots.pop(root, None)

    def set_edge(self, src: str, field: str, dst: str | None) -> None:
        if src not in self.objects:
            raise ValueError(f"edge source {src} is missing")
        if dst is not None and dst not in self.objects:
            raise ValueError(f"edge target {dst} is missing")
        self.edges[src][field] = dst

    def reachable(self) -> set[str]:
        live: set[str] = set()
        stack = list(self.roots.values())
        while stack:
            obj = stack.pop()
            if obj in live:
                continue
            live.add(obj)
            for child in self.edges[obj].values():
                if child is not None:
                    stack.append(child)
        return live

    def collect(self) -> set[str]:
        live = self.reachable()
        dead = self.objects - live
        for obj in sorted(dead):
            self.destroyed[obj] += 1
            if self.destroyed[obj] != 1:
                raise ValueError(f"{obj} destroyed {self.destroyed[obj]} times")
        self.objects -= dead
        for obj in list(self.edges):
            if obj not in self.objects:
                del self.edges[obj]
            else:
                for field, child in list(self.edges[obj].items()):
                    if child is not None and child not in self.objects:
                        self.edges[obj][field] = None
        return live


SCENARIOS = {
    "two_cycle": [
        ("allocate", "A"),
        ("allocate", "B"),
        ("root", "a", "A"),
        ("root", "b", "B"),
        ("edge", "A", "next", "B"),
        ("edge", "B", "next", "A"),
        ("unroot", "a"),
        ("unroot", "b"),
        ("collect",),
    ],
    "rooted_cycle": [
        ("allocate", "A"),
        ("allocate", "B"),
        ("root", "a", "A"),
        ("edge", "A", "next", "B"),
        ("edge", "B", "next", "A"),
        ("collect",),
    ],
    "parent_cycle": [
        ("allocate", "Box"),
        ("allocate", "A"),
        ("allocate", "B"),
        ("root", "box", "Box"),
        ("root", "a", "A"),
        ("root", "b", "B"),
        ("edge", "A", "next", "B"),
        ("edge", "B", "next", "A"),
        ("edge", "Box", "child", "A"),
        ("unroot", "a"),
        ("unroot", "b"),
        ("collect",),
        ("unroot", "box"),
        ("collect",),
    ],
    "external_child": [
        ("allocate", "A"),
        ("allocate", "B"),
        ("allocate", "C"),
        ("root", "keep", "C"),
        ("root", "a", "A"),
        ("root", "b", "B"),
        ("edge", "A", "next", "B"),
        ("edge", "B", "next", "A"),
        ("edge", "A", "child", "C"),
        ("unroot", "a"),
        ("unroot", "b"),
        ("collect",),
    ],
    "cross_type_cycle": [
        ("allocate", "A"),
        ("allocate", "B"),
        ("allocate", "Arr"),
        ("allocate", "S1"),
        ("allocate", "S2"),
        ("root", "a", "A"),
        ("root", "b", "B"),
        ("root", "arr", "Arr"),
        ("root", "s1", "S1"),
        ("root", "s2", "S2"),
        ("edge", "A", "str", "S1"),
        ("edge", "A", "arr", "Arr"),
        ("edge", "Arr", "elem0", "B"),
        ("edge", "B", "next", "A"),
        ("edge", "B", "str", "S2"),
        ("unroot", "a"),
        ("unroot", "b"),
        ("unroot", "arr"),
        ("unroot", "s1"),
        ("unroot", "s2"),
        ("collect",),
    ],
    "large_array_cycle": [
        ("allocate", "Arr"),
        ("allocate", "Leaf"),
        ("root", "arr", "Arr"),
        ("root", "leaf", "Leaf"),
        *[("allocate", f"N{i}") for i in range(1, 128)],
        *[("edge", f"N{i}", "arr", "Arr") for i in range(1, 128)],
        *[("edge", "Arr", f"e{i}", f"N{i}") for i in range(1, 128)],
        ("edge", "Arr", "e0", "Leaf"),
        ("unroot", "leaf"),
        ("unroot", "arr"),
        ("collect",),
    ],
    "multi_component_cycle": [
        ("allocate", "C1a"),
        ("allocate", "C1b"),
        ("allocate", "C2a"),
        ("allocate", "C2b"),
        ("allocate", "Root"),
        ("root", "r", "Root"),
        ("edge", "C1a", "next", "C1b"),
        ("edge", "C1b", "next", "C1a"),
        ("edge", "C2a", "next", "C2b"),
        ("edge", "C2b", "next", "C2a"),
        ("edge", "Root", "child", "C2a"),
        ("collect",),
        ("unroot", "r"),
        ("collect",),
    ],
}


def apply(graph: Graph, op: tuple) -> None:
    kind = op[0]
    if kind == "allocate":
        graph.allocate(op[1])
    elif kind == "root":
        graph.add_root(op[1], op[2])
    elif kind == "unroot":
        graph.remove_root(op[1])
    elif kind == "edge":
        graph.set_edge(op[1], op[2], op[3])
    elif kind == "collect":
        graph.collect()
    else:
        raise ValueError(f"unknown op {kind}")


def run_scenario(name: str) -> dict:
    graph = Graph()
    for op in SCENARIOS[name]:
        apply(graph, op)
    live = sorted(graph.reachable() if graph.roots else graph.objects)
    return {
        "scenario": name,
        "live": live,
        "destroyed": dict(graph.destroyed),
        "live_count": len(live),
    }


def verify_trace(expected: dict, observed: dict) -> list[str]:
    """Validate an observed lifecycle trace against reachability expectations.

    Detects: leaks, missing destruction, double destruction, premature
    destruction, and incorrect reclamation of reachable objects.
    """
    errors: list[str] = []
    if observed.get("live_count") != expected["live_count"]:
        if (observed.get("live_count") or 0) > expected["live_count"]:
            errors.append(
                f"leak: observed live_count={observed.get('live_count')} "
                f"expected={expected['live_count']}"
            )
        else:
            errors.append(
                f"premature_destruction: observed live_count={observed.get('live_count')} "
                f"expected={expected['live_count']}"
            )
    exp_live = set(expected.get("live", []))
    obs_destroyed = observed.get("destroyed", {})
    for obj in sorted(exp_live):
        if obs_destroyed.get(obj, 0) > 0:
            errors.append(f"reachable_reclaimed: live object {obj} was destroyed")
    for obj, count in sorted(expected.get("destroyed", {}).items()):
        got = obs_destroyed.get(obj, 0)
        if got < count:
            errors.append(f"missing_destroy: {obj} destroyed {got} times, expected {count}")
        elif got > count:
            errors.append(f"double_destroy: {obj} destroyed {got} times, expected {count}")
    for obj, got in sorted(obs_destroyed.items()):
        if obj not in expected.get("destroyed", {}) and obj not in exp_live and got > 1:
            errors.append(f"double_destroy: {obj} destroyed {got} times")
    return errors


def detect_bad_trace(kind: str) -> str:
    two = run_scenario("two_cycle")
    rooted = run_scenario("rooted_cycle")
    if kind == "leak":
        errs = verify_trace(two, {"live_count": 2, "destroyed": {}})
        return "leak" if any("leak:" in e for e in errs) else "missed-leak"
    if kind == "double_destroy":
        errs = verify_trace(two, {"live_count": 0, "destroyed": {"A": 2, "B": 1}})
        return "double-destroy" if any("double_destroy:" in e for e in errs) else "missed-double-destroy"
    if kind == "missing_destroy":
        errs = verify_trace(two, {"live_count": 0, "destroyed": {"A": 1}})
        return "missing-destroy" if any("missing_destroy:" in e for e in errs) else "missed-missing-destroy"
    if kind == "premature":
        errs = verify_trace(rooted, {"live_count": 0, "destroyed": {"A": 1, "B": 1}})
        return "premature" if any("premature_destruction:" in e for e in errs) else "missed-premature"
    if kind == "reachable_reclaimed":
        errs = verify_trace(rooted, {"live_count": 2, "destroyed": {"A": 1}})
        return (
            "reachable-reclaimed"
            if any("reachable_reclaimed:" in e for e in errs)
            else "missed-reachable-reclaimed"
        )
    return "unknown"


def run_seeded_random_checks(seed: int, trials: int = 25) -> list[str]:
    """Deterministically generate random object graphs and verify oracle invariants."""
    import random

    rng = random.Random(seed)
    failures: list[str] = []
    for trial in range(trials):
        g = Graph()
        n = rng.randint(2, 10)
        names = [f"N{i}" for i in range(n)]
        for name in names:
            g.allocate(name)
        for name in names:
            if rng.random() < 0.45:
                g.add_root(f"r_{name}", name)
        for name in names:
            for field in ("f0", "f1"):
                if rng.random() < 0.5:
                    g.set_edge(name, field, rng.choice(names))
        expected_live = g.reachable()
        expected_dead = set(names) - expected_live
        got_live = g.collect()
        if got_live != expected_live:
            failures.append(f"seed={seed} trial={trial}: live mismatch")
        if set(g.destroyed.keys()) != expected_dead or any(v != 1 for v in g.destroyed.values()):
            failures.append(f"seed={seed} trial={trial}: destroy mismatch {g.destroyed}")
        # Drop all remaining roots and collect again; nothing may survive.
        for r in list(g.roots.keys()):
            g.remove_root(r)
        g.collect()
        if g.objects:
            failures.append(f"seed={seed} trial={trial}: objects leaked after unroot: {g.objects}")
        if set(g.destroyed.keys()) != set(names) or any(v != 1 for v in g.destroyed.values()):
            failures.append(f"seed={seed} trial={trial}: final destroy mismatch {g.destroyed}")
    return failures


KINDS = {"n": "class", "d": "subclass", "a": "array", "f": "closure", "s": "string", "b": "strbuf"}
LEAVES = "sb"
GLOBALS = 4  # REPLAY_GLOBALS in test_managed_graph.c


def generate_trial(rng) -> tuple[list[str], list[list[int]]]:
    """One random mutator run: runtime operations and, for every collection,
    the objects that reachability says are alive.

    Like a compiled program, it only touches objects it can still reach.
    """
    g = Graph()
    ops: list[str] = []
    expected: list[list[int]] = []
    slots: dict[int, int] = {}
    roots: list[tuple[str, int]] = []
    next_root = 0

    def add_root(obj: int) -> None:
        nonlocal next_root
        name = f"r{next_root}"
        next_root += 1
        g.add_root(name, str(obj))
        roots.append((name, obj))

    def collect() -> None:
        g.collect()
        ops.append("c")
        expected.append(sorted(int(o) for o in g.objects))

    def set_global(slot: int, obj: int) -> None:
        name = f"g{slot}"
        if name in g.roots:
            g.remove_root(name)
        if obj >= 0:
            g.add_root(name, str(obj))
        ops.append(f"g {slot} {obj}")

    # Few roots and many edges make garbage cycles likely.
    limit = rng.choice((6, 14, 40))
    for _ in range(rng.randint(15, 30 + 4 * limit)):
        choice = rng.random()
        live = sorted(int(o) for o in g.reachable())
        if choice < 0.30 and len(slots) < limit:
            obj = len(slots)
            kind = rng.choice("nnddaaffsb")
            slots[obj] = 0 if kind in LEAVES else rng.randint(1, 5)
            g.allocate(str(obj))
            ops.append(f"n {obj} {kind} {slots[obj]}")
            if live and rng.random() < 0.2:
                # A temporary: something may refer to it, but no variable does.
                if slots[obj]:
                    dst = rng.choice(live)
                    g.add_root("temporary", str(obj))
                    g.set_edge(str(obj), "0", str(dst))
                    g.remove_root("temporary")
                    ops.append(f"e {obj} 0 {dst}")
                owners = [o for o in live if slots[o]]
                if owners and rng.random() < 0.7:
                    src = rng.choice(owners)
                    slot = rng.randrange(slots[src])
                    g.set_edge(str(src), str(slot), str(obj))
                    ops.append(f"e {src} {slot} {obj}")
                ops.append(f"- {obj}")
            else:
                add_root(obj)
        elif choice < 0.38 and live:
            # Replacing a root, or clearing it as move and drop do.
            set_global(rng.randrange(GLOBALS), -1 if rng.random() < 0.25 else rng.choice(live))
        elif choice < 0.72 and live:
            owners = [o for o in live if slots[o]]
            if not owners:
                continue
            src = rng.choice(owners)
            slot = rng.randrange(slots[src])
            dst = -1 if rng.random() < 0.15 else rng.choice(live)
            g.set_edge(str(src), str(slot), None if dst < 0 else str(dst))
            ops.append(f"e {src} {slot} {dst}")
        elif choice < 0.78 and live:
            obj = rng.choice(live)
            ops.append(f"+ {obj}")
            add_root(obj)
        elif choice < 0.96 and roots:
            name, obj = roots.pop(rng.randrange(len(roots)))
            g.remove_root(name)
            ops.append(f"- {obj}")
        else:
            collect()
    collect()
    for slot in range(GLOBALS):
        set_global(slot, -1)
    rng.shuffle(roots)
    for name, obj in roots:
        g.remove_root(name)
        ops.append(f"- {obj}")
    collect()
    if expected[-1]:
        raise ValueError("oracle kept objects without roots")
    ops.append("t")
    return ops, expected


def compare_replay(expected: list[list[list[int]]], output: str) -> list[str]:
    """Check the runtime's report against reachability for every collection."""
    failures: list[str] = []
    seen: dict[int, list[list[str]]] = defaultdict(list)
    ended: dict[int, int] = {}
    for line in output.splitlines():
        fields = line.split()
        if fields and fields[0] == "c":
            seen[int(fields[1])].append(fields[2:])
        elif fields and fields[0] == "t":
            ended[int(fields[1])] = int(fields[2])
    for trial, checkpoints in enumerate(expected):
        got = seen[trial]
        if len(got) != len(checkpoints):
            failures.append(f"trial {trial}: {len(got)} of {len(checkpoints)} collections reported")
            continue
        for index, want in enumerate(checkpoints):
            want_ids = [str(o) for o in want]
            if got[index] != want_ids:
                leaked = sorted(set(got[index]) - set(want_ids))
                lost = sorted(set(want_ids) - set(got[index]))
                failures.append(f"trial {trial} collection {index}: leaked or corrupt {leaked}, freed early {lost}")
                break
        if ended.get(trial) != 0:
            failures.append(f"trial {trial}: {ended.get(trial)} objects left at the end")
    return failures


def run_fuzz(runtime: str, seed: int, trials: int) -> int:
    import random
    import subprocess

    rng = random.Random(seed)
    script: list[str] = []
    expected = []
    for _ in range(trials):
        ops, checkpoints = generate_trial(rng)
        script.extend(ops)
        expected.append(checkpoints)
    proc = subprocess.run([runtime, "replay"], input="\n".join(script) + "\n",
                          capture_output=True, text=True)
    failures = compare_replay(expected, proc.stdout)
    if proc.returncode != 0:
        failures.insert(0, f"runtime exited with {proc.returncode}: {proc.stderr[-2000:]}")

    # The comparison itself must notice a leaked, a lost and an unreported object.
    lines = proc.stdout.splitlines()
    for name, bad in (("leak", [lines[0] + " 999"] + lines[1:]),
                      ("missing collection", lines[1:]),
                      ("end count", lines[:-1] + [f"t {trials - 1} 1"])):
        if not compare_replay(expected, "\n".join(bad)):
            failures.append(f"comparison did not detect an injected {name}")
    live_line = next((i for i, l in enumerate(lines) if l[0] == "c" and len(l.split()) > 2), None)
    if live_line is None:
        failures.append("no collection had live objects")
    else:
        bad = list(lines)
        bad[live_line] = " ".join(bad[live_line].split()[:-1])
        if not compare_replay(expected, "\n".join(bad)):
            failures.append("comparison did not detect an injected early free")

    # Again without weak references, which would hide use after free.
    unobserved = subprocess.run([runtime, "replay_unobserved"], input="\n".join(script) + "\n",
                                capture_output=True, text=True)
    counts = [[[len(ids)] for ids in checkpoints] for checkpoints in expected]
    failures.extend(f"unobserved {f}" for f in compare_replay(counts, unobserved.stdout))
    if unobserved.returncode != 0:
        failures.insert(0, f"unobserved replay exited with {unobserved.returncode}: "
                           f"{unobserved.stderr[-2000:]}")

    collections = sum(len(c) for c in expected)
    if failures:
        print(f"seed={seed}: {len(failures)} failure(s)", file=sys.stderr)
        print("\n".join(failures[:20]), file=sys.stderr)
        return 1
    kinds = {k: sum(1 for op in script if op.startswith("n ") and op.split()[2] == k)
             for k in KINDS}
    print(f"graph fuzz passed (seed={seed}, trials={trials}, collections={collections}, "
          f"operations={len(script)}, objects="
          + ", ".join(f"{KINDS[k]}:{n}" for k, n in kinds.items()) + ")")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--scenario", choices=sorted(SCENARIOS))
    parser.add_argument("--self-check", action="store_true")
    parser.add_argument("--compare-runtime")
    parser.add_argument("--fuzz-runtime", help="replay random graphs in this test_managed_graph")
    parser.add_argument("--seed", type=int, default=20261221)
    parser.add_argument("--random-trials", type=int, default=25)
    args = parser.parse_args()
    if args.fuzz_runtime:
        return run_fuzz(args.fuzz_runtime, args.seed, args.random_trials)
    if args.compare_runtime:
        import subprocess
        expected = {
            "two_cycle": run_scenario("two_cycle"),
            "rooted_cycle": run_scenario("rooted_cycle"),
            "parent_cycle": run_scenario("parent_cycle"),
            "cross_type_cycle": run_scenario("cross_type_cycle"),
            "large_array_cycle": run_scenario("large_array_cycle"),
            "multi_component_cycle": run_scenario("multi_component_cycle"),
        }
        proc = subprocess.run([args.compare_runtime], capture_output=True, text=True)
        if proc.returncode != 0:
            print(proc.stdout)
            print(proc.stderr, file=sys.stderr)
            return 1
        observed = {}
        for line in proc.stdout.splitlines():
            line = line.strip()
            if line.startswith("{"):
                row = json.loads(line)
                observed[row["scenario"]] = row
        failures = []
        two_obs = observed.get("two_cycle", {})
        failures.extend(
            f"two_cycle: {e}"
            for e in verify_trace(
                expected["two_cycle"],
                {
                    "live_count": two_obs.get("live_count"),
                    "destroyed": {
                        "A": two_obs.get("destroyed_a", 0),
                        "B": two_obs.get("destroyed_b", 0),
                    },
                },
            )
        )
        rooted_obs = observed.get("rooted_cycle", {})
        failures.extend(
            f"rooted_cycle: {e}"
            for e in verify_trace(
                expected["rooted_cycle"],
                {
                    "live_count": rooted_obs.get("live_count"),
                    "destroyed": {
                        "A": 0 if rooted_obs.get("a_alive") else 1,
                        "B": 0 if rooted_obs.get("b_alive") else 1,
                    },
                },
            )
        )
        parent_obs = observed.get("parent_cycle", {})
        failures.extend(
            f"parent_cycle: {e}"
            for e in verify_trace(
                expected["parent_cycle"],
                {
                    "live_count": parent_obs.get("live_count"),
                    "destroyed": {
                        "A": parent_obs.get("destroyed_a", 0),
                        "B": parent_obs.get("destroyed_b", 0),
                        "Box": parent_obs.get("destroyed_box", 0),
                    },
                },
            )
        )
        cross_obs = observed.get("cross_type_cycle", {})
        failures.extend(
            f"cross_type_cycle: {e}"
            for e in verify_trace(
                expected["cross_type_cycle"],
                {
                    "live_count": cross_obs.get("live_count"),
                    "destroyed": {
                        "A": cross_obs.get("destroyed_a", 0),
                        "B": cross_obs.get("destroyed_b", 0),
                        "Arr": cross_obs.get("destroyed_arr", 0),
                        "S1": cross_obs.get("destroyed_s1", 0),
                        "S2": cross_obs.get("destroyed_s2", 0),
                    },
                },
            )
        )
        large_obs = observed.get("large_array_cycle", {})
        if large_obs.get("live_count") != expected["large_array_cycle"]["live_count"]:
            failures.append(f"large_array_cycle: live_count={large_obs.get('live_count')}")
        if not large_obs.get("destroyed_arr") or not large_obs.get("destroyed_leaf") or not large_obs.get("all_nodes_dead"):
            failures.append(f"large_array_cycle: incomplete destroy {large_obs}")
        if large_obs.get("array_info_count") != 0:
            failures.append(f"large_array_cycle: array_info_count={large_obs.get('array_info_count')}")
        multi_obs = observed.get("multi_component_cycle", {})
        if multi_obs.get("mid_live_count") != 3:
            failures.append(f"multi_component_cycle: mid_live_count={multi_obs.get('mid_live_count')}, expected 3")
        failures.extend(
            f"multi_component_cycle: {e}"
            for e in verify_trace(
                expected["multi_component_cycle"],
                {
                    "live_count": multi_obs.get("live_count"),
                    "destroyed": {
                        "C1a": multi_obs.get("destroyed_c1a", 0),
                        "C1b": multi_obs.get("destroyed_c1b", 0),
                        "C2a": multi_obs.get("destroyed_c2a", 0),
                        "C2b": multi_obs.get("destroyed_c2b", 0),
                        "Root": multi_obs.get("destroyed_root", 0),
                    },
                },
            )
        )
        if failures:
            print("\n".join(failures), file=sys.stderr)
            return 1
        print("graph oracle runtime comparison passed")
        return 0
    if args.self_check:
        two = run_scenario("two_cycle")
        rooted = run_scenario("rooted_cycle")
        child = run_scenario("external_child")
        parent = run_scenario("parent_cycle")
        cross = run_scenario("cross_type_cycle")
        failures = []
        if two["live_count"] != 0 or two["destroyed"] != {"A": 1, "B": 1}:
            failures.append(f"two_cycle {two}")
        if rooted["live"] != ["A", "B"]:
            failures.append(f"rooted_cycle {rooted}")
        if child["live"] != ["C"] or child["destroyed"].get("A") != 1:
            failures.append(f"external_child {child}")
        if parent["live_count"] != 0 or parent["destroyed"] != {"A": 1, "B": 1, "Box": 1}:
            failures.append(f"parent_cycle {parent}")
        if cross["live_count"] != 0 or cross["destroyed"] != {
            "A": 1, "B": 1, "Arr": 1, "S1": 1, "S2": 1
        }:
            failures.append(f"cross_type_cycle {cross}")
        large = run_scenario("large_array_cycle")
        if large["live_count"] != 0 or len(large["destroyed"]) != 129:
            failures.append(f"large_array_cycle {large['live_count']} {len(large['destroyed'])}")
        multi = run_scenario("multi_component_cycle")
        if multi["live_count"] != 0 or multi["destroyed"] != {
            "C1a": 1, "C1b": 1, "C2a": 1, "C2b": 1, "Root": 1
        }:
            failures.append(f"multi_component_cycle {multi}")
        expected_bad = {
            "leak": "leak",
            "double_destroy": "double-destroy",
            "missing_destroy": "missing-destroy",
            "premature": "premature",
            "reachable_reclaimed": "reachable-reclaimed",
        }
        for kind, expected_tag in expected_bad.items():
            got = detect_bad_trace(kind)
            if got != expected_tag:
                failures.append(f"negative check {kind}: got {got}, expected {expected_tag}")
        failures.extend(run_seeded_random_checks(args.seed, args.random_trials))
        if failures:
            print("\n".join(failures), file=sys.stderr)
            return 1
        print(f"graph oracle self-check passed (seed={args.seed}, trials={args.random_trials})")
        return 0
    if not args.scenario:
        parser.error("choose --scenario or --self-check")
    print(json.dumps(run_scenario(args.scenario), sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
