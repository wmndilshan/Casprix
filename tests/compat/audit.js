#!/usr/bin/env node
/*
 * Compiles and runs every Casprix program in the repository with each backend
 * and compares the outcome with tests/compat/manifest.json.
 *
 *   node tests/compat/audit.js --compiler build/casprix [options]
 *     --backends a,b     of: legacy, native, direct, cvm (default: all)
 *     --only text        only programs whose path contains the text
 *     --jobs n           programs at a time (default 4)
 *     --report file      write every result as JSON
 *     --verbose          list every program, not only the unexpected ones
 *     --evidence dir     keep what a wrong result was made from (the program,
 *                        generated source, output) and how it repeats; default:
 *                        casprix-compat-failures in the temporary directory
 *
 * The manifest says what a program is and what it has to do:
 *   class    executable   compiles and runs
 *            gui          links where the GUI runtime exists; never launched
 *            library      declarations only: checked, but not a program
 *            invalid      must be rejected
 *            unsupported  uses a feature no MIR backend has; must be rejected
 *            stale        written for an older language; must be rejected
 *            foreign      declares a C function that ships beside it, so it
 *                         compiles but does not link on its own
 *   error    text the rejection has to contain
 *   note     why, for people
 *   exit     exit code (default 0)
 *   stdout   exact output, when it was worked out independently of the compiler
 *   aborts   true for a program that must stop with a runtime trap
 *   run      false for programs that serve, wait for input or open a window
 *   except   { backend: "why" } where that backend is known not to follow this
 *
 * Exit status: 0 if everything is as the manifest says, 1 if not. A program
 * that is missing from the manifest, or listed there but gone, counts as wrong.
 */
'use strict';
const { execFile, execFileSync } = require('child_process');
const crypto = require('crypto');
const fs = require('fs');
const os = require('os');
const path = require('path');

const ROOT = path.resolve(__dirname, '..', '..');
const MODES = {
    legacy: ['--legacy-backend'], native: ['--native'],
    direct: ['--mir-native-direct'], cvm: ['--execute'],
};
const COMPILE_LIMIT = 60000;
const RUN_LIMIT = 10000;

function options(argv) {
    const o = { backends: Object.keys(MODES), only: '', jobs: 4, verbose: false };
    for (let i = 0; i < argv.length; i++) {
        const value = () => { if (++i >= argv.length) throw new Error(`${argv[i - 1]} needs a value`); return argv[i]; };
        switch (argv[i]) {
            case '--compiler': o.compiler = path.resolve(value()); break;
            case '--backends': o.backends = value().split(','); break;
            case '--only': o.only = value(); break;
            case '--jobs': o.jobs = Number(value()); break;
            case '--report': o.report = path.resolve(value()); break;
            case '--verbose': o.verbose = true; break;
            case '--evidence': o.evidence = path.resolve(value()); break;
            default: throw new Error(`unknown option ${argv[i]}`);
        }
    }
    if (!o.compiler) throw new Error('--compiler is required');
    o.evidence = o.evidence || path.join(process.env.CASPRIX_TEST_TMP || os.tmpdir(), 'casprix-compat-failures');
    for (const b of o.backends) if (!MODES[b]) throw new Error(`unknown backend ${b}`);
    return o;
}

// The legacy backend leaks some temporaries (documented); a sanitizer build
// still checks its programs for memory errors.
const LEGACY_ENV = { ...process.env, ASAN_OPTIONS: 'detect_leaks=0' };

function run(file, args, cwd, limit, env = process.env) {
    return new Promise(resolve => {
        const started = Date.now();
        const child = execFile(file, args, { cwd, env, timeout: limit, maxBuffer: 1 << 26, windowsHide: true },
            (error, stdout, stderr) => {
                const clean = s => s.replace(/\r/g, '').replace(/\x1b\[[0-9;]*m/g, '');
                resolve({
                    code: error ? (error.killed ? 'timeout' : error.code ?? error.signal) : 0,
                    stdout: clean(stdout), stderr: clean(stderr), ms: Date.now() - started,
                });
            });
        child.stdin.end();
    });
}

/* The line that explains a failed compilation. */
function diagnostic(result) {
    const lines = (result.stderr + '\n' + result.stdout).split('\n').map(s => s.trim());
    return (lines.find(s => /undefined reference|error|MIR_CAPABILITY|has no GUI/i.test(s) && !/^\|/.test(s)) || '').slice(0, 240);
}

/* An executable that ran and gave a wrong result: is it the executable, or was
 * it this one run? Saved beside the program, with a second compilation. */
async function keepEvidence(o, dir, program, result, exe, env) {
    const kept = path.join(o.evidence, `${path.basename(program.file, '.cpx')}-${result.backend}-${process.pid}`);
    const about = file => fs.existsSync(file)
        ? { bytes: fs.statSync(file).size, sha256: crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex') } : null;
    const record = { program, result, executable: about(exe), compiler: { path: o.compiler, ...about(o.compiler) },
        time: new Date().toISOString(), load: os.loadavg(), jobs: o.jobs, repeats: [] };
    for (let i = 0; i < 20; i++) {
        const again = await run(exe, [], dir, RUN_LIMIT, env);
        record.repeats.push({ exit: again.code, same: again.stdout === result.stdout, stdout: again.stdout.slice(0, 200), stderr: again.stderr.slice(0, 200), ms: again.ms });
    }
    if (result.backend === 'native')
        await run(o.compiler, ['--emit-c', '-o', path.join(dir, 'program'), path.join(ROOT, program.file)], ROOT, COMPILE_LIMIT);
    fs.mkdirSync(o.evidence, { recursive: true });
    fs.writeFileSync(path.join(dir, 'result.json'), JSON.stringify(record, null, 1));
    fs.cpSync(dir, kept, { recursive: true });
    const same = record.repeats.filter(r => r.same).length;
    result.evidence = `${same} of 20 repeats of the same executable gave this output; kept in ${kept}`;
}

/* One program with one backend, in a directory of its own. */
async function attempt(o, scratch, program, backend) {
    const dir = fs.mkdtempSync(path.join(scratch, `${backend}-`));
    const source = path.join(ROOT, program.file);
    const base = path.join(dir, 'program');
    const result = { file: program.file, backend };
    try {
        if (backend === 'cvm') {
            const checked = await run(o.compiler, ['--check-only', '--mir', source], ROOT, COMPILE_LIMIT);
            result.compile = checked.code;
            if (checked.code !== 0) { result.diagnostic = diagnostic(checked); return result; }
            if (program.run === false || program.class === 'gui') return result;
            const ran = await run(o.compiler, ['--execute', source], dir, RUN_LIMIT);
            const body = ran.stdout.replace(/^  Prepared MIR:.*\n/m, '');
            /* 65 and 70 are the compiler's own failures, with a message. */
            if ((ran.code === 65 || ran.code === 70) && /\[ERROR\]|error/.test(ran.stdout + ran.stderr)) {
                result.compile = ran.code;
                result.diagnostic = (ran.stderr + ran.stdout).split('\n').find(s => /error|trap|not available|entry point/i.test(s));
                return result;
            }
            Object.assign(result, { exit: ran.code, stdout: body, stderr: ran.stderr, ms: ran.ms });
            return result;
        }
        const compiled = await run(o.compiler, [...MODES[backend], '-o', base, source], ROOT, COMPILE_LIMIT);
        result.compile = compiled.code;
        result.compileMs = compiled.ms;
        if (compiled.code !== 0) { result.diagnostic = diagnostic(compiled); return result; }
        const exe = process.platform === 'win32' ? `${base}.exe` : base;
        if (!fs.existsSync(exe)) { result.compile = 'no output'; return result; }
        if (program.run === false || program.class === 'gui') return result;
        const env = backend === 'legacy' ? LEGACY_ENV : process.env;
        const ran = await run(exe, [], dir, RUN_LIMIT, env);
        Object.assign(result, { exit: ran.code, stdout: ran.stdout, stderr: ran.stderr, ms: ran.ms });
        const known = program.except && program.except[backend];
        if (program.class !== 'unknown' && !known && problem(program, result)) await keepEvidence(o, dir, program, result, exe, env);
        return result;
    } finally {
        fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
    }
}

/* A process result has 32 bits on Windows and 8 elsewhere and in the CVM. */
function sameExit(result, wanted) {
    const narrow = result.backend === 'cvm' || process.platform !== 'win32';
    return narrow ? (result.exit & 255) === (wanted & 255) && typeof result.exit === 'number'
                  : result.exit === wanted;
}

const ABORT_CODES = [3221226505, 3221225501, 'SIGABRT', 'SIGILL', 'SIGTRAP'];

/* Null if the result is what the manifest asks for, otherwise what is wrong. */
function problem(program, result) {
    const { backend, compile, diagnostic: why = '' } = result;
    if (compile === 'timeout') return 'compiler timeout';
    if (program.class === 'gui' && compile === 74 && /has no GUI/.test(why)) return null;
    if (program.class === 'library') {
        /* Legacy accepts a file without an entry point. */
        if (compile === 0) return backend === 'legacy' || backend === 'cvm' ? null : 'linked without an entry point';
        return compile === 65 && /no entry point/.test(why) ? null : `rejected (${compile}): ${why}`;
    }
    if (program.class === 'foreign')
        return (backend === 'cvm' ? compile === 0 || compile === 70 : compile === 74) ? null : `expected only the link to fail, got ${compile}: ${why}`;
    if (program.class !== 'executable' && program.class !== 'gui') {
        if (compile === 0) return `should not compile (${program.class})`;
        if (compile !== 65) return `expected a reported error, got ${compile}: ${why}`;
        return program.error && !why.includes(program.error) ? `reported ${why}` : null;
    }
    if (program.aborts && backend === 'cvm') return compile === 70 ? null : `did not trap (${compile})`;
    if (compile !== 0) return `does not compile (${compile}): ${why}`;
    if (program.run === false || program.class === 'gui') return null;
    if (program.aborts) return ABORT_CODES.includes(result.exit) ? null : `exit ${result.exit}, expected an abort`;
    if (!sameExit(result, program.exit ?? 0)) return `exit ${result.exit}, expected ${program.exit ?? 0}`;
    if (result.stdout !== (program.stdout ?? '')) return `printed ${JSON.stringify(result.stdout.slice(0, 160))} in ${result.ms} ms; errors: ${JSON.stringify(result.stderr.slice(0, 300))}`;
    return null;
}

async function main() {
    const o = options(process.argv.slice(2));
    const manifest = JSON.parse(fs.readFileSync(path.join(__dirname, 'manifest.json'), 'utf8')).programs;
    const known = new Map(manifest.map(p => [p.file, p]));
    const files = execFileSync('git', ['ls-files', 'examples', 'tests', 'stdlib'], { cwd: ROOT })
        .toString().split('\n').map(s => s.trim()).filter(f => f.endsWith('.cpx'));
    const programs = files.filter(f => f.includes(o.only)).map(file => known.get(file) || { file, class: 'unknown' });
    const gone = manifest.filter(p => !files.includes(p.file));
    const scratch = fs.mkdtempSync(path.join(process.env.CASPRIX_TEST_TMP || os.tmpdir(), 'casprix-compat-'));
    const jobs = programs.flatMap(p => o.backends.map(b => [p, b]));
    const results = [];
    let next = 0;
    try {
        await Promise.all(Array.from({ length: o.jobs }, async () => {
            while (next < jobs.length) {
                const [program, backend] = jobs[next++];
                const result = await attempt(o, scratch, program, backend);
                result.class = program.class;
                result.problem = program.class === 'unknown' ? 'not in the manifest' : problem(program, result);
                result.known = !!(result.problem && program.except && program.except[backend]);
                result.stale = !!(!result.problem && program.except && program.except[backend]);
                results.push(result);
            }
        }));
    } finally {
        fs.rmSync(scratch, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
    }
    results.sort((a, b) => a.file < b.file ? -1 : a.file > b.file ? 1 : o.backends.indexOf(a.backend) - o.backends.indexOf(b.backend));
    let wrong = gone.length;
    for (const p of gone) console.log(`GONE        ${p.file}`);
    for (const r of results) {
        const state = r.stale ? 'NOW PASSES' : !r.problem ? 'ok' : r.known ? 'known' : 'WRONG';
        if (state === 'WRONG' || state === 'NOW PASSES') wrong++;
        else if (!o.verbose) continue;
        console.log(`${state.padEnd(11)} ${r.backend.padEnd(7)} ${r.file}${r.problem ? ': ' + r.problem : ''}`);
        if (r.evidence) console.log(`            ${r.evidence}`);
    }
    console.log(`\n${programs.length} programs`);
    for (const b of o.backends) {
        const of = results.filter(r => r.backend === b);
        const ran = of.filter(r => r.class === 'executable');
        console.log(`${b.padEnd(7)} executable: ${ran.filter(r => !r.problem).length} of ${ran.length} as expected, ` +
            `${ran.filter(r => r.compile !== 0).length} do not compile; ` +
            `other: ${of.filter(r => r.class !== 'executable' && !r.problem).length} of ${of.length - ran.length} as expected`);
    }
    if (o.report) fs.writeFileSync(o.report, JSON.stringify({
        platform: `${process.platform}-${process.arch}`, compiler: o.compiler, results }, null, 1));
    process.exit(wrong ? 1 : 0);
}
main().catch(error => { console.error(error.message); process.exit(2); });
