// The time limit of run_program.js, also when this process is busy as it passes.
'use strict';
const assert = require('assert');
const runProgram = require('./run_program');

const node = (source, limit) => runProgram(process.execPath, ['-e', source], limit);
const busy = ms => { const end = Date.now() + ms; while (Date.now() < end); };

(async () => {
    let r = await node('console.log("out"); console.error("err"); process.exitCode = 7', 60000);
    assert.deepStrictEqual([r.code, r.stdout, r.stderr], [7, 'out\n', 'err\n']);

    r = await node('console.log("before"); setInterval(() => {}, 1000)', 3000);
    assert.deepStrictEqual([r.code, r.stdout], ['timeout', 'before\n']);

    r = await runProgram('no-such-program-here', [], 1000);
    assert.strictEqual(r.code, 'ENOENT');

    r = await node('process.stdout.write("x".repeat(1 << 20))', 60000);
    assert.deepStrictEqual([r.code, r.stdout.length], [0, 1 << 20]);

    // It ends long before the limit, but the limit passes before anybody looks.
    for (let i = 0; i < 10; i++) {
        const pending = node('console.log("hello")', 1500);
        setImmediate(() => busy(2000));
        r = await pending;
        assert.ok(r.code === 'timeout' || r.stdout === 'hello\n', `run ${i}: ${JSON.stringify(r)}`);
    }
    console.log('run_program: passed');
})().catch(error => { console.error(error); process.exit(1); });
