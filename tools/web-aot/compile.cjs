// Fixed build-time runner. The command only loads/compiles; never green-flags SB3.
'use strict';
const path = require('node:path');
const [runtime, input, output] = process.argv.slice(2);
if (!runtime || !input || !output) throw new Error('compiler.js input.sb3 aot.json required');
const createXyo = require(path.resolve(runtime));
const memory = new WebAssembly.Memory({initial: 256, maximum: 32768});
createXyo({
  wasmMemory: memory,
  locateFile: name => name.endsWith('.wasm') ? path.join(path.dirname(runtime), 'compiler.wasm') : name,
  arguments: ['web-aot-export', input, output],
}).catch(error => {
  if (error && error.name === 'ExitStatus') process.exitCode = error.status | 0;
  else { console.error(error); process.exitCode = 1; }
});
