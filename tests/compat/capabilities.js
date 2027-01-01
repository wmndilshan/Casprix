#!/usr/bin/env node
/*
 * One small program for each language feature, run with every backend. This is
 * the source of the table in docs/architecture/backend-capabilities.md.
 *
 *   node tests/compat/capabilities.js --compiler build/casprix [options]
 *     --switch-compiler file  a compiler whose interpreter was built without
 *                             computed goto; adds the "cvm-switch" column
 *     --only text             only features whose name contains the text
 *     --markdown              print the table for the document
 *
 * Every program returns 18, traps, or must be refused. `expect` holds the
 * exceptions; without one a backend has to pass:
 *   refused   a reported compile error (exit 65)
 *   broken    a known defect: does not build, crashes or gives a wrong result
 * Exit status 0 if every cell is as expected, 1 if not. A cell that is better
 * than expected also counts as a difference, so that the table stays true.
 */
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const runProgram = require('./run_program');

const BOX = `class Box { mut v: int
 mut next: Box }
func box(v: int) -> Box { let b: Box = new Box()
 b.v = v
 return b }
`;
const MIR = ['native', 'direct', 'spill', 'cvm', 'cvm-switch'];
const all = (what, ...backends) => Object.fromEntries(backends.map(b => [b, what]));
const NOWHERE = all('refused', 'legacy', ...MIR);

const FEATURES = [
    { name: 'Integers of every width', source: `func main() -> int { let a: i64 = 5000000000
 let b: i8 = 7i8
 if a / 1000000000 == 5 { if b == 7i8 { return (17 % 5) + (1 << 3) + (12 & 10) } }
 return 0 }` },
    { name: 'Floating point', expect: all('refused', 'direct', 'spill'), source: `func main() -> int { let a: float = 1.5
 let b: f32 = 0.5f32
 if a * 2.0 == 3.0 { if b + b == 1.0f32 { return 18 } }
 return 0 }` },
    { name: 'Integer conversions with as', source: `func main() -> int { let a: i64 = 530i64
 return a as u8 as int }` },
    { name: 'Floating-point conversions with as', expect: all('refused', 'direct', 'spill', 'legacy'), source: `func cut(x: float) -> int { return x as int }
func main() -> int { return cut(18.9) }` },
    { name: 'Loops, break, continue', source: `func main() -> int { mut t: int = 0
 for i in 0..10 { if i == 3 { continue }
  if i == 7 { break }
  t = t + i }
 return t }` },
    { name: 'Recursion', source: `func f(n: int) -> int { if n == 0 { return 0 }
 return 3 + f(n - 1) }
func main() -> int { return f(6) }` },
    { name: 'Match with returning arms', source: `func f(x: int) -> int { match x { 0..5 => { return 4 }
 5 => { return 14 }
 _ => { return 6 } } }
func main() -> int { return f(1) + f(5) }` },
    { name: 'Enums', source: `enum Col { Red, Blue, Green }
func f(c: Col) -> int { match c { Col.Red => { return 1 }
 Col.Blue => { return 18 }
 Col.Green => { return 3 } } }
func main() -> int { return f(Col.Blue) }` },
    { name: 'Enums with values', expect: { legacy: 'refused' }, source: `enum Sh { Dot, Rect(w: int, h: int), Tag(string, Sh) }
func f(s: Sh) -> int { match s { Dot => { return 0 }
 Tag("a", Rect(w, _)) => { return w }
 Tag(_, t) => { return f(t) }
 Rect(w, h) => { return w * h } } }
func main() -> int { return f(Sh.Tag("a", Sh.Rect(3, 9))) + f(Sh.Tag("b", Sh.Rect(3, 5))) }` },
    { name: 'Generic enums and ?', expect: { legacy: 'refused' }, source: `enum Result<T, E> { Ok(T), Err(E) }
func half(n: int) -> Result<int, string> { if n % 2 == 1 { return Result<int, string>.Err("odd") }
 return Result<int, string>.Ok(n / 2) }
func quarter(n: int) -> Result<int, string> { return half(half(n)?) }
func f(n: int) -> int { match quarter(n) { Ok(q) => { return q }
 Err(e) => { return 8 } } }
func main() -> int { return f(40) + f(6) }` },
    { name: 'Match with a value', expect: { legacy: 'refused' }, source: `func f(x: int) -> int { return 2 * match x { 0..5 => 4, 5 => 5, _ => 6 } }
func main() -> int { return f(1) + f(5) }` },
    { name: 'Structs', source: `struct P { x: int
 y: int }
func main() -> int { let p: P = new P()
 p.x = 10
 p.y = 8
 return p.x + p.y }` },
    { name: 'Struct literals', expect: { legacy: 'refused' }, source: `struct P { x: int
 y: int = 8 }
func main() -> int { let p: P = P { x: 10 }
 return p.x + p.y }` },
    { name: 'Unions', expect: NOWHERE, source: `union U { a: int, b: float }
func main() -> int { return 18 }` },
    { name: 'Methods in impl blocks', source: `trait Sum { func sum() -> int }
struct P { x: int, y: int }
impl Sum for P { func sum() -> int => this.x + this.y }
impl P { func add(self: &mut P, n: int) -> void { self.x += n } }
func main() -> int { let p: P = new P()
 p.add(18)
 return p.sum() }` },
    { name: 'Field initializers', source: `class A { public mut v: int = 10
 public mut s: string = "a" + "b" }
class C extends A { public mut w: int = 8 }
func main() -> int { let c: C = new C()
 if c.s != "ab" { return 1 }
 return c.v + c.w }` },
    { name: 'Classes', source: `${BOX}func main() -> int { let a: Box = box(18)
 a.next = box(3)
 return a.v }` },
    { name: 'Reference cycles', source: `${BOX}func main() -> int { let a: Box = box(18)
 a.next = a
 return a.next.v }` },
    { name: 'Virtual dispatch and super', source: `class A { func f() -> int { return 1 } }
class C extends A { func f() -> int { return super.f() + 17 } }
func main() -> int { let a: A = new C()
 return a.f() }` },
    { name: 'Static class fields', source: `class C { static mut n: int = 5 }
func main() -> int { C.n += 13
 return C.n }` },
    { name: 'Module variables', source: `${BOX}mut g: Box = box(10)
mut k: int = 3
func main() -> int { k = 8
 return g.v + k }` },
    { name: 'Generic functions and classes', source: `func id<T>(x: T) -> T => x
class Cell<T> { mut v: T
 func Cell(v: T) { this.v = v } }
func main() -> int { let c: Cell<int> = new Cell<int>(9)
 return id<int>(9) + c.v }` },
    { name: 'Arrays of scalars', source: `func main() -> int { let a: Array<int> = [4, 5, 9]
 mut t: int = 0
 for x in a { t = t + x }
 return t }` },
    { name: 'Arrays of objects', source: `${BOX}func main() -> int { mut a: Array<Box> = [box(1), box(2)]
 a[0] = box(16)
 return a[0].v + a[1].v }` },
    { name: 'Fixed arrays', expect: { legacy: 'refused' }, source: `func main() -> int { mut a: [int; 3] = [4, 5, 9]
 a[0] = 4
 return a[0] + a[1] + a[2] }` },
    { name: 'Fixed arrays in objects', expect: { legacy: 'refused' }, source: `struct S { mut a: [int; 3] }
func main() -> int { let s: S = new S()
 s.a = [4, 5, 9]
 return s.a[0] + s.a[1] + s.a[2] }` },
    { name: 'Borrowed slices', source: `func sum(s: [int]) -> int { mut t: int = 0
 for x in s { t = t + x }
 return t }
func main() -> int { let a: Array<int> = [1, 4, 5, 9]
 return sum(a[1..4]) }` },
    { name: 'Array bounds checks', trap: true, expect: { legacy: 'broken' }, source: `func at(a: Array<int>, i: int) -> int { return a[i] }
func main() -> int { return at([1, 2], 5) }` },
    { name: 'Fixed array bounds checks', trap: true, expect: { legacy: 'refused' }, source: `func at(i: int) -> int { let a: [int; 3] = [1, 2, 3]
 return a[i] }
func main() -> int { return at(3) }` },
    { name: 'Empty reference checks', trap: true, expect: { legacy: 'broken' }, source: `class N { mut next: N
 v: int }
func main() -> int { return new N().next.v }` },
    { name: 'Division by zero stops', trap: true, source: `func d(a: int, b: int) -> int { return a / b }
func main() -> int { return d(4, 0) }` },
    { name: 'Strings', source: `func main() -> int { let s: string = "ab" + "cd"
 if s == "abcd" { return 18 }
 return 0 }` },
    { name: 'String buffers', expect: { legacy: 'refused' }, source: `func main() -> int { mut b: strbuf = strbuf_new()
 b.append("abc")
 if b.len() == 3 { return 18 }
 return 0 }` },
    { name: 'print', stdout: 'hi \u221a\n', source: `func main() -> int { print("hi \u221a")
 return 18 }` },
    { name: 'Function values', source: `func ap(f: lambda(int) -> int) -> int { return f(8) }
func main() -> int { return ap(|x: int| => x + 10) }` },
    { name: 'Closures that outlive their function', expect: { legacy: 'refused' }, source: `func mk(n: int) -> lambda(int) -> int { return |x: int| => x + n }
func main() -> int { let f = mk(10)
 return f(8) }` },
    { name: 'Capture of a variable changed later', expect: { legacy: 'broken', ...all('refused', ...MIR) }, source: `func main() -> int { mut n: int = 10
 let f = |x: int| => x + n
 n = 11
 return f(8) }` },
    { name: 'C functions', expect: all('refused', 'cvm', 'cvm-switch'), source: `extern func strlen(s: string) -> int
func main() -> int { return strlen("abc") + 15 }` },
    { name: 'try and throw', expect: { legacy: 'refused' }, source: `class E { mut c: int }
func f(x: int) -> int { if x > 1 { throw new E() }
 return x }
func main() -> int { mut r: int = 0
 try { r = f(2) } catch (e: E) { r = 18 }
 return r }` },
    { name: 'async and await', expect: NOWHERE, source: `async func f() -> int { return 18 }
async func g() -> int { return await f() }
func main() -> int { return 18 }` },
];

async function run(file, args, env) {
    const result = await runProgram(file, args, 60000, { env: { ...process.env, ...env } });
    return { ...result, stdout: result.stdout.replace(/\r/g, '').replace(/^  Prepared MIR:.*\n/m, '') };
}

// The legacy backend leaks some temporaries (documented); a sanitizer build
// still checks its programs for memory errors.
const LEGACY_ENV = { ASAN_OPTIONS: 'detect_leaks=0' };
const ABORTS = [3221226505, 3221225501, 'SIGABRT', 'SIGILL', 'SIGTRAP'];

/* ok, refused, or what went wrong. */
async function cell(o, dir, feature, index, backend) {
    const source = path.join(dir, `f${index}.cpx`);
    let ran;
    if (backend.startsWith('cvm')) {
        ran = await run(backend === 'cvm' ? o.compiler : o.switchCompiler, ['--execute', source], { CASPRIX_CVM_ARC_STATS: '1' });
        if (ran.code === 65) return 'refused';
        if (ran.code === 70) return feature.trap ? 'ok'
            : /not available|not registered|extern/i.test(ran.stdout + ran.stderr) ? 'refused' : 'traps';
    } else {
        const flag = { legacy: '--legacy-backend', native: '--native' }[backend] || '--mir-native-direct';
        const base = path.join(dir, `f${index}_${backend}`);
        const built = await run(o.compiler, [flag, '-o', base, source], { CASPRIX_DIRECT_SPILL_ALL: backend === 'spill' ? '1' : '0' });
        if (built.code === 65) return 'refused';
        if (built.code !== 0) return `does not build (${built.code})`;
        ran = await run(process.platform === 'win32' ? `${base}.exe` : base, [], { CASPRIX_NATIVE_ARC_STATS: '1', ...(backend === 'legacy' ? LEGACY_ENV : {}) });
    }
    if (feature.trap) return ABORTS.includes(ran.code) ? 'ok' : `does not stop (${ran.code})`;
    if (ran.code !== 18) return `returns ${ran.code}`;
    if (ran.stdout !== (feature.stdout ?? '')) return `prints ${JSON.stringify(ran.stdout)}`;
    /* A native program that allocates nothing prints no statistics. */
    const manages = /new |Array<|string|strbuf|lambda/.test(feature.source);
    if (backend !== 'legacy' && !/unreclaimed=0\b/.test(ran.stderr) && (manages || /unreclaimed=/.test(ran.stderr))) return 'leaks';
    return 'ok';
}

async function main() {
    const o = { only: '' };
    const argv = process.argv.slice(2);
    for (let i = 0; i < argv.length; i++) {
        if (argv[i] === '--compiler') o.compiler = path.resolve(argv[++i]);
        else if (argv[i] === '--switch-compiler') o.switchCompiler = path.resolve(argv[++i]);
        else if (argv[i] === '--only') o.only = argv[++i];
        else if (argv[i] === '--markdown') o.markdown = true;
        else throw new Error(`unknown option ${argv[i]}`);
    }
    if (!o.compiler) throw new Error('--compiler is required');
    const backends = ['native', 'direct', 'spill', 'cvm', ...(o.switchCompiler ? ['cvm-switch'] : []), 'legacy'];
    const features = FEATURES.filter(f => f.name.includes(o.only));
    const dir = fs.mkdtempSync(path.join(process.env.CASPRIX_TEST_TMP || os.tmpdir(), 'casprix-caps-'));
    const table = features.map(() => ({}));
    try {
        features.forEach((f, i) => fs.writeFileSync(path.join(dir, `f${i}.cpx`), f.source + '\n'));
        const jobs = features.flatMap((f, i) => backends.map(b => [f, i, b]));
        await Promise.all([0, 1, 2, 3].map(async () => {
            while (jobs.length) {
                const [f, i, b] = jobs.shift();
                table[i][b] = await cell(o, dir, f, i, b);
            }
        }));
    } finally {
        fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
    }
    let wrong = 0;
    if (o.markdown) console.log(`| Feature | ${backends.join(' | ')} |\n|${' --- |'.repeat(backends.length + 1)}`);
    features.forEach((f, i) => {
        const cells = backends.map(b => {
            const got = table[i][b];
            const seen = got === 'ok' || got === 'refused' ? got : 'broken';
            const wanted = (f.expect || {})[b] || 'ok';
            if (seen === wanted) return got === 'ok' ? 'yes' : got;
            wrong++;
            console.error(`WRONG ${b}: ${f.name}: ${got}, expected ${wanted}`);
            return `**${got}**`;
        });
        if (o.markdown) console.log(`| ${f.name} | ${cells.join(' | ')} |`);
    });
    console.log(`${o.markdown ? '\n' : ''}${features.length} features, ${backends.length} backends, ${wrong} different from expected`);
    process.exit(wrong ? 1 : 0);
}
main().catch(error => { console.error(error.message); process.exit(2); });
