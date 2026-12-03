// run.js
//
// Loads a richc app's module and runs it on a canvas, for a page's own script to call. richc's
// app.js, gl.js, fs.js, print.js and time.js supply the module's imports and drive it.
//
// There are two builds of each app. <name>-threads.wasm needs shared memory, which a browser allows
// only on a page that is cross-origin isolated, so it is loaded only then, and only if the site has
// it; otherwise <name>.wasm, which has no threads, is. GitHub Pages cannot send the headers that
// isolate a page, so there it is always <name>.wasm.

import { createApp } from './app.js';
import { createFs } from './fs.js';
import { createGl } from './gl.js';
import { createPrint } from './print.js';
import { createTime } from './time.js';


// The bytes of the build of name to run, from beside the page, and whether it is the one with
// threads.
async function fetchBuild(name) {
    if (crossOriginIsolated) {
        const response = await fetch(`${name}-threads.wasm`);

        if (response.ok) {
            return { bytes: await response.arrayBuffer(), threaded: true };
        }
    }

    const response = await fetch(`${name}.wasm`);

    if (!response.ok) {
        throw new Error(`${name}.wasm: ${response.status} ${response.statusText}`);
    }

    return { bytes: await response.arrayBuffer(), threaded: false };
}


// Run the app called name on canvas: its start export, then its frame loop. Returns false if the
// browser has no WebGL2, which the app has been told; throws if the app cannot start.
export async function runApp(name, canvas) {
    // The GL context comes first: the module expects it ready when it starts
    const gl = createGl(canvas);
    const app = createApp(canvas);
    const fs = createFs();
    const print = createPrint();
    const time = createTime();
    const imports = { richc: { ...app.imports, ...gl.imports, ...fs.imports, ...print.imports, ...time.imports } };
    const { bytes, threaded } = await fetchBuild(name);
    const module = await WebAssembly.compile(bytes);

    // Only the threaded build needs threads.js, which only its site has
    const threads = threaded ? await import('./threads.js') : null;
    const memory = threads ? threads.createMemory(bytes) : null;

    if (memory) {
        imports.env = { memory };
    }

    const instance = await WebAssembly.instantiate(module, imports);

    app.bind(instance);
    gl.bind(instance);
    fs.bind(instance);
    print.bind(instance);
    time.bind(instance);

    if (threads) {
        await threads.startThreads(instance, module, memory);
    }

    const result = instance.exports.start();
    if (result !== 0) {
        throw new Error(`start returned ${result}`);
    }

    app.run(instance);
    return gl.available;
}
