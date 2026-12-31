// SPDX-License-Identifier: MIT. Copyright (c) 2026 LayerFirst CAD Contributors.
/**
 * Runs the STEP converter once in its own worker, like a program that is started and ends.
 * In:  { args: string[], files: { [path]: Uint8Array }, collect: string, wasm?: Uint8Array }
 *      wasm: use these bytes instead of fetching step.wasm. Without args the converter is only loaded.
 * Out: { started: true } once it is loaded, { line } while it works, then { code, output, files } with every file
 *      below `collect`, or { error }.
 */
import createStep from './step.mjs';

const parent = (path) => path.slice(0, path.lastIndexOf('/')) || '/';

self.onmessage = async ({ data: { args, files, collect, wasm } }) => {
  let ended = ''; // Why the converter gave up. The error it throws does not say.
  try {
    const output = [];
    let fail;
    const broken = new Promise((_, reject) => { fail = reject; });
    const print = (line) => { output.push(line); self.postMessage({ line }); };
    const options = { print, printErr: (line) => output.push(line), onAbort: (why) => { ended = String(why || 'aborted'); } };
    if (wasm) {
      options.instantiateWasm = (imports, done) => {
        WebAssembly.instantiate(wasm, imports).then(({ instance, module }) => done(instance, module)).catch(fail);
        return {};
      };
    }
    const { FS, callMain } = await Promise.race([createStep(options), broken]);
    self.postMessage({ started: true });
    if (!args) return;
    for (const [path, bytes] of Object.entries(files)) { FS.mkdirTree(parent(path)); FS.writeFile(path, bytes); }
    FS.mkdirTree(collect);
    const code = callMain([...args]);
    // Running out of memory ends the converter. Whatever it had written by then is not the whole answer.
    if (ended) throw new Error(ended);
    if (args[0] === 'mesh-to-step' && code && output.some(line => /unknown command/i.test(line))) {
      throw new Error('This STEP converter does not support mesh conversion. Reset it or choose a newer one.');
    }
    const made = {};
    const walk = (dir) => {
      for (const name of FS.readdir(dir)) {
        if (name === '.' || name === '..') continue;
        const path = `${dir}/${name}`;
        if (FS.isDir(FS.stat(path).mode)) walk(path); else if (!(path in files)) made[path] = FS.readFile(path);
      }
    };
    walk(collect);
    self.postMessage({ code, output: output.join('\n'), files: made }, Object.values(made).map((f) => f.buffer));
  } catch (e) {
    self.postMessage({ error: ended || String(e?.message ?? e) });
  }
};
