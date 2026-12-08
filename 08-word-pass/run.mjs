// Run Jratch via the wasm build:  node run.mjs part1.jr < input.txt
import { readFileSync } from "node:fs";

const wasm = readFileSync(new URL("./build/jratch.wasm", import.meta.url));
const path = process.argv[2];
if (!path) { console.error("usage: node run.mjs program.jr < input.txt"); process.exit(2); }
const src = readFileSync(path);
const input = readFileSync(0);
const name = Buffer.from(path + "\0");

let memory;
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_write: (ptr, len) => process.stdout.write(new Uint8Array(memory.buffer, ptr, len).slice()),
    host_fail: () => { throw Object.assign(new Error("jratch failed"), { jratch: true }); },
  },
});
memory = instance.exports.memory;
const { jratch_buffer, jratch_main } = instance.exports;

const ptr = jratch_buffer(src.length + input.length + name.length);
if (!ptr) throw new Error("program + input too large");
const mem = new Uint8Array(memory.buffer, ptr);
mem.set(src);
mem.set(input, src.length);
mem.set(name, src.length + input.length);
try {
  jratch_main(ptr + src.length + input.length, ptr, src.length, ptr + src.length, input.length);
} catch (e) {
  if (!e.jratch) throw e;
  process.exitCode = 1;
}
