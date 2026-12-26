// Compile time, executable size, run time and objects left allocated for four
// small programs on every native backend. With several compilers it shows
// whether a change made anything slower. Not a test: times depend on the host.
//
//   node tests/benchmarks/compare_backends.js build/dev/casprix [other/casprix ...]
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

const programs = {
    loops: `func main() -> int {
    mut s: int = 0
    mut i: int = 0
    while i < 30000000 {
        s = (s * 31 + i) % 1000003
        i = i + 1
    }
    return s % 100
}
`,
    calls: `func fib(n: int) -> int {
    if n < 2 { return n }
    return fib(n - 1) + fib(n - 2)
}
func main() -> int { return fib(35) % 100 }
`,
    arrays: `func main() -> int {
    mut a: Array<int> = [1, 2, 3, 4, 5, 6, 7, 8]
    mut s: int = 0
    mut i: int = 0
    while i < 10000000 {
        let k: int = i % 8
        a[k] = (a[k] + i) % 1000
        s = (s + a[k]) % 1000003
        i = i + 1
    }
    return s % 100
}
`,
    objects: `class Box {
    mut v: int
    func Box(v: int) { this.v = v }
    func get() -> int { return this.v }
}
func main() -> int {
    mut s: int = 0
    mut i: int = 0
    while i < 500000 {
        let b: Box = new Box(i)
        s = (s + b.get()) % 1000003
        i = i + 1
    }
    return s % 100
}
`,
};

const modes = {
    'legacy': ['--legacy-backend'],
    '--native': ['--native'],
    '--native -O0': ['--native', '-O0'],
    'direct': ['--mir-native-direct'],
};

const compilers = process.argv.slice(2).map((file) => path.resolve(file));
if (compilers.length === 0) {
    console.error('usage: node compare_backends.js <casprix> [other casprix ...]');
    process.exit(64);
}

const runs = 3;
const work = fs.mkdtempSync(path.join(process.env.CASPRIX_TEST_TMP || os.tmpdir(), 'casprix-bench-'));
const env = { ...process.env, CASPRIX_NATIVE_ARC_STATS: '1' };
const exe = process.platform === 'win32' ? '.exe' : '';

function timed(file, args) {
    const start = process.hrtime.bigint();
    const result = spawnSync(file, args, { env, encoding: 'utf8' });
    return { ms: Number(process.hrtime.bigint() - start) / 1e6, result };
}
const median = (list) => list.sort((a, b) => a - b)[list.length >> 1];

let failed = false;
console.log('| Program | Backend | Compiler | Compile ms | Bytes | Run ms | Exit | Left allocated |');
console.log('| --- | --- | --- | ---: | ---: | ---: | ---: | --- |');
for (const [name, source] of Object.entries(programs)) {
    const input = path.join(work, `${name}.cpx`);
    fs.writeFileSync(input, source);
    const exits = new Set();
    for (const [mode, options] of Object.entries(modes)) {
        compilers.forEach((compiler, index) => {
            const output = path.join(work, `${name}_${index}_${options.join('')}`);
            const compile = [];
            let last;
            for (let i = 0; i < runs; i++) {
                last = timed(compiler, [...options, input, '-o', output]);
                compile.push(last.ms);
            }
            if (last.result.status !== 0) {
                failed = true;
                console.log(`| ${name} | ${mode} | ${index + 1} | failed | | | | |`);
                return;
            }
            timed(output + exe, []); // warm-up
            const run = [];
            for (let i = 0; i < runs; i++) {
                last = timed(output + exe, []);
                run.push(last.ms);
            }
            exits.add(last.result.status);
            const left = /unreclaimed=(\d+)/.exec(last.result.stderr + last.result.stdout);
            if (left && left[1] !== '0') failed = true;
            console.log(`| ${name} | ${mode} | ${index + 1} | ${median(compile).toFixed(0)} | ` +
                `${fs.statSync(output + exe).size} | ${median(run).toFixed(0)} | ` +
                `${last.result.status} | ${left ? left[1] : 'no objects'} |`);
        });
    }
    if (exits.size > 1) {
        failed = true;
        console.log(`\n${name}: the backends disagree about the result\n`);
    }
}
fs.rmSync(work, { recursive: true, force: true });
process.exit(failed ? 1 : 0);
