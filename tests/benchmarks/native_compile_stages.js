// Where `--native` spends its time: the compiler itself, the C compiler, the
// assembler and the linker, for small programs and for large literals and deep
// loops. Not a test: times depend on the host.
//
//   node tests/benchmarks/native_compile_stages.js [--runs N] [--only text] casprix [other casprix ...]
//
// Stages are measured one by one with the same options the driver uses for
// optimized programs, so they do not add up exactly to the time of the driver.
// What takes longer than 5 seconds is measured three times only.
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

const args = process.argv.slice(2);
let runs = 7;
let only = '';
while (args[0] === '--runs' || args[0] === '--only') {
    const [name, value] = args.splice(0, 2);
    if (name === '--runs') runs = Number(value);
    else only = value || '';
}
if (args.length === 0 || !(runs > 0)) {
    console.error('usage: node native_compile_stages.js [--runs N] [--only text] <casprix> [other casprix ...]');
    process.exit(64);
}

const literal = (n) => `func main() -> int {
 let xs: Array<int> = [${Array.from({ length: n }, (_, i) => i % 97).join(', ')}]
 mut t: int = 0
 for x in xs { t = t + x }
 return t % 100 }
`;
const loops = (n) => `func main() -> int { mut t: int = 0
${Array.from({ length: n }, (_, i) => `for at${i} in 0..2 {\nif at${i} == 1 { break }\n`).join('')} t = t + 18
${'}\n'.repeat(n)} return t }
`;
const programs = {
    empty: 'func main() -> int { return 0 }\n',
    objects: `class Box { mut v: int
 func Box(v: int) { this.v = v } }
func main() -> int { mut s: int = 0
 for i in 0..1000 { let b: Box = new Box(i)
 s = s + b.v }
 return s % 100 }
`,
    'literal of 500': literal(500),
    'literal of 2000': literal(2000),
    'loops 12 deep': loops(12),
    'loops 20 deep': loops(20),
};

const work = fs.mkdtempSync(path.join(process.env.CASPRIX_TEST_TMP || os.tmpdir(), 'casprix-stages-'));
const exe = process.platform === 'win32' ? '.exe' : '';

function measure(file, argv) {
    const times = [];
    let count = runs + 1; // The first run fills the caches and does not count
    for (let i = 0; i < count; i++) {
        const start = process.hrtime.bigint();
        const result = spawnSync(file, argv, { encoding: 'utf8' });
        const ms = Number(process.hrtime.bigint() - start) / 1e6;
        if (result.status !== 0) throw new Error(`${file} ${argv.join(' ')}\n${result.stderr}`);
        if (i === 0 && ms > 5000) count = 3; // Caches do not matter then
        if (i > 0 || count === 3) times.push(ms);
    }
    times.sort((a, b) => a - b);
    return { median: times[times.length >> 1], low: times[0], high: times[times.length - 1] };
}
const show = (t) => `${t.median.toFixed(0)} (${t.low.toFixed(0)}-${t.high.toFixed(0)})`;

const start = measure('gcc', ['--version']);
const cc1 = spawnSync('gcc', ['-print-prog-name=cc1'], { encoding: 'utf8' }).stdout.trim();
const startCc1 = measure(cc1, ['--version']);
// On Windows, a virus scanner can make this most of the time of a small program.
console.log(`Starting and ending gcc: ${show(start)} ms, its compiler cc1: ${show(startCc1)} ms. Median (lowest-highest) of ${runs} runs, in ms.\n`);
console.log('| Program | Compiler | To C | C bytes | C to assembly | Assembler | --native, all | Exe bytes |');
console.log('| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |');
let failed = false;
for (const [name, source] of Object.entries(programs)) {
    if (!name.includes(only)) continue;
    const base = path.join(work, name.replace(/ /g, '_'));
    fs.writeFileSync(`${base}.cpx`, source);
    args.forEach((file, index) => {
        const casprix = path.resolve(file);
        try {
            const toC = measure(casprix, ['--emit-c', '--opt-level=2', '-o', base, `${base}.cpx`]);
            const cc = measure('gcc', ['-O2', '-S', '-o', `${base}.s`, `${base}.c`]);
            const as = measure('gcc', ['-c', '-o', `${base}.o`, `${base}.s`]);
            const all = measure(casprix, ['--native', '--opt-level=2', '-o', `${base}_exe`, `${base}.cpx`]);
            console.log(`| ${name} | ${index + 1} | ${show(toC)} | ${fs.statSync(`${base}.c`).size} | ` +
                `${show(cc)} | ${show(as)} | ${show(all)} | ${fs.statSync(`${base}_exe${exe}`).size} |`);
        } catch (e) {
            failed = true;
            console.log(`| ${name} | ${index + 1} | failed: ${e.message.split('\n')[0]} |`);
        }
    });
}
fs.rmSync(work, { recursive: true, force: true });
process.exit(failed ? 1 : 0);
