// Run NINELIVES via the wasm build:  node run.mjs part1.nl < input.txt
import { readFileSync } from "node:fs";

const wasm = readFileSync(new URL("./build/nl.wasm", import.meta.url));
const src = readFileSync(process.argv[2]);
const input = readFileSync(0);

let memory;
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_write: (ptr, len) => process.stdout.write(new Uint8Array(memory.buffer, ptr, len).slice()),
    host_fail: () => { throw Object.assign(new Error("nl failed"), { nl: true }); },
  },
});
memory = instance.exports.memory;
const { nl_buffer, nl_main } = instance.exports;

const ptr = nl_buffer(src.length + input.length);
if (!ptr) throw new Error("program + input too large");
new Uint8Array(memory.buffer, ptr).set(src);
new Uint8Array(memory.buffer, ptr + src.length).set(input);
try {
  nl_main(ptr, src.length, ptr + src.length, input.length);
} catch (e) {
  if (!e.nl) throw e;
  process.exitCode = 1;
}
