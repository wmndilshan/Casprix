// What each cycle collection policy costs on different object graphs. The
// counts are exact and repeat; only the times depend on the host. Not a test,
// but a program that leaves objects behind or changes its result fails it.
//
//   node tests/benchmarks/collector_policies.js <casprix> [--json file]
//        [--only text] [--runs n] [--policies a,b]
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

const NODE = `class Node {
    mut next: Node
    mut v: int
    func Node(v: int) { this.v = v }
}
func ring(v: int) -> int {
    let a: Node = new Node(v)
    let b: Node = new Node(v + 1)
    a.next = b
    b.next = a
    return a.next.v
}
func list(n: int) -> Node {
    mut head: Node = new Node(0)
    mut i: int = 1
    while i < n {
        let one: Node = new Node(i)
        one.next = head
        head = one
        i = i + 1
    }
    return head
}
func walk(head: Node, n: int) -> int {
    mut at: Node = head
    mut s: int = 0
    mut i: int = 1
    while i < n {
        s = (s + at.v) % 1000003
        at = at.next
        i = i + 1
    }
    return s
}
`;

/* Every program prints its result, so the policies can be compared. */
const workloads = {
    // No references at all: never a suspect.
    'leaf objects': `class Box { mut v: int
    func Box(v: int) { this.v = v } }
func main() -> int {
    mut s: int = 0
    mut i: int = 0
    while i < 300000 { let b: Box = new Box(i) s = (s + b.v) % 1000003 i = i + 1 }
    print(s)
    return 0
}`,
    // A long list that stays alive and is walked again and again.
    'walk a list': `${NODE}func main() -> int {
    let head: Node = list(5000)
    mut s: int = 0
    mut i: int = 0
    while i < 20 { s = (s + walk(head, 5000)) % 1000003 i = i + 1 }
    print(s)
    return 0
}`,
    // Only small garbage: what the immediate policy is good at.
    'small rings': `${NODE}func main() -> int {
    mut s: int = 0
    mut i: int = 0
    while i < 100000 { s = (s + ring(i)) % 1000003 i = i + 1 }
    print(s)
    return 0
}`,
    // Small garbage beside a large live graph that is in use.
    'rings beside a list': `${NODE}func main() -> int {
    let head: Node = list(3000)
    mut at: Node = head
    mut s: int = 0
    mut i: int = 0
    while i < 2900 { s = (s + ring(i) + at.v) % 1000003 at = at.next i = i + 1 }
    print(s)
    return 0
}`,
    // One large cycle that grows and dies.
    'large ring': `${NODE}func main() -> int {
    mut s: int = 0
    mut k: int = 0
    while k < 10 {
        let last: Node = new Node(0)
        mut head: Node = last
        mut i: int = 1
        while i < 10000 {
            let one: Node = new Node(i)
            one.next = head
            head = one
            i = i + 1
        }
        last.next = head
        s = (s + head.v) % 1000003
        k = k + 1
    }
    print(s)
    return 0
}`,
    // Few suspects that hold a lot of memory: 2000 rings of 200 objects.
    'heavy rings': `${NODE}func one(v: int) -> int {
    let last: Node = new Node(v)
    let head: Node = list(200)
    mut at: Node = head
    mut i: int = 1
    while i < 200 { at = at.next i = i + 1 }
    at.next = last
    last.next = head
    return head.v
}
func main() -> int {
    mut s: int = 0
    mut i: int = 0
    while i < 200 { s = (s + one(i)) % 1000003 i = i + 1 }
    print(s)
    return 0
}`,
    // Objects read out of an array.
    'array of objects': `${NODE}func main() -> int {
    mut all: Array<Node> = [new Node(0), new Node(1), new Node(2), new Node(3), new Node(4), new Node(5), new Node(6), new Node(7)]
    mut s: int = 0
    mut i: int = 0
    while i < 200000 { let n: Node = all[i % 8] s = (s + n.v) % 1000003 i = i + 1 }
    print(s)
    return 0
}`,
    // The same small object captured again and again.
    'closures': `${NODE}func apply(f: lambda(int) -> int, v: int) -> int { return f(v) }
func main() -> int {
    let n: Node = new Node(3)
    mut s: int = 0
    mut i: int = 0
    while i < 100000 { let f = |x: int| => x + n.v
        s = (s + apply(f, i)) % 1000003 i = i + 1 }
    print(s)
    return 0
}`,
};

const argv = process.argv.slice(2);
const options = { runs: 3, only: '', policies: 'backoff,fixed:1,fixed:16,fixed:256,fixed:4096,work' };
let compiler;
for (let i = 0; i < argv.length; i++) {
    const name = /^--(json|only|runs|policies)$/.exec(argv[i]);
    if (name) options[name[1]] = argv[++i];
    else compiler = path.resolve(argv[i]);
}
if (!compiler) {
    console.error('usage: node collector_policies.js <casprix> [--json file] [--only text] [--runs n] [--policies a,b]');
    process.exit(64);
}

const work = fs.mkdtempSync(path.join(process.env.CASPRIX_TEST_TMP || os.tmpdir(), 'casprix-gc-'));
const exe = process.platform === 'win32' ? '.exe' : '';
const median = list => [...list].sort((a, b) => a - b)[list.length >> 1];
const LIMIT = 5000;
const results = [];
let failed = false;

console.log('| Workload | Policy | Run ms (min-max) | Collector ms | Collections | Fruitless | Suspects | Peak waiting | Reclaimed | Nodes + edges | Peak objects |');
console.log('| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |');
for (const [name, source] of Object.entries(workloads)) {
    if (!name.includes(options.only)) continue;
    const base = path.join(work, name.replace(/\W+/g, '_'));
    fs.writeFileSync(`${base}.cpx`, source);
    const built = spawnSync(compiler, ['--native', '-o', base, `${base}.cpx`], { encoding: 'utf8' });
    if (built.status !== 0) {
        console.log(`| ${name} | does not compile | ${(built.stderr + built.stdout).slice(-400)}`);
        failed = true;
        continue;
    }
    let expected;
    for (const policy of options.policies.split(',')) {
        const env = { ...process.env, CASPRIX_GC_POLICY: policy };
        const ms = [];
        let plain, stats;
        /* Timed without statistics; the counts come from a run of their own. */
        spawnSync(base + exe, [], { env, timeout: LIMIT }); // warm-up
        for (let i = 0; i < Number(options.runs); i++) {
            const start = process.hrtime.bigint();
            plain = spawnSync(base + exe, [], { env, encoding: 'utf8', timeout: LIMIT });
            ms.push(Number(process.hrtime.bigint() - start) / 1e6);
            if (plain.error) break;
        }
        if (plain.error) {
            results.push({ name, policy, timeout: true });
            console.log(`| ${name} | ${policy} | over ${LIMIT} | | | | | | | | |`);
            continue;
        }
        const counted = spawnSync(base + exe, [], { env: { ...env, CASPRIX_NATIVE_ARC_STATS: '2' }, encoding: 'utf8', timeout: LIMIT });
        stats = Object.fromEntries([...counted.stderr.matchAll(/(\w+)=([\d.]+)/g)].map(m => [m[1], Number(m[2])]));
        expected ??= plain.stdout;
        const wrong = plain.status !== 0 || plain.stdout !== expected || stats.unreclaimed !== 0;
        if (wrong) failed = true;
        results.push({ name, policy, ms, ...stats, wrong });
        console.log(`| ${name} | ${policy}${wrong ? ' WRONG' : ''} | ${median(ms).toFixed(0)} (${Math.min(...ms).toFixed(0)}-${Math.max(...ms).toFixed(0)}) | ` +
            `${(stats.gc_ms ?? 0).toFixed(1)} | ${stats.collections} | ${stats.fruitless} | ${stats.suspects} | ${stats.peak_suspects} | ` +
            `${stats.reclaimed} | ${stats.nodes + stats.edges} | ${stats.peak_objects} |`);
    }
}
fs.rmSync(work, { recursive: true, force: true });
if (options.json) fs.writeFileSync(options.json, JSON.stringify(results, null, 1));
process.exit(failed ? 1 : 0);
