/*
 * Runs a program with a time limit and returns what it did:
 *   { code, stdout, stderr, ms }
 * code is the exit code, the name of the signal that ended it, 'timeout', or
 * the reason why it did not start.
 *
 * execFile of Node has a limit too, but closes the pipes when it passes. If the
 * program ended with 0 before the signal reached it, which happens when this
 * process or the whole computer was busy, the result was a success with empty
 * output. Here a program that ends by itself is never a timeout, and output
 * that was given up is never a success.
 */
'use strict';
const { spawn } = require('child_process');

const GIVE_UP = 5000; // For processes that the program started and left behind

module.exports = function runProgram(file, args, limit, options = {}) {
    return new Promise(resolve => {
        const started = Date.now();
        const output = { stdout: [], stderr: [] };
        let failure = null, stopped = false, givenUp = false, last = null;
        const child = spawn(file, args, { ...options, windowsHide: true });
        const timer = setTimeout(() => {
            stopped = true;
            child.kill();
            last = setTimeout(() => {
                givenUp = true;
                child.kill('SIGKILL');
                child.stdout.destroy();
                child.stderr.destroy();
            }, GIVE_UP);
        }, limit);
        for (const name of ['stdout', 'stderr'])
            child[name].on('data', part => output[name].push(part));
        child.stdin.on('error', () => {}); // It may end without reading
        child.stdin.end();
        child.on('error', error => { failure = error.code || error.message; });
        child.on('close', (code, signal) => {
            clearTimeout(timer);
            clearTimeout(last);
            resolve({
                code: failure || (givenUp || (stopped && signal) ? 'timeout' : signal || code),
                stdout: Buffer.concat(output.stdout).toString(),
                stderr: Buffer.concat(output.stderr).toString(),
                ms: Date.now() - started,
            });
        });
    });
};
