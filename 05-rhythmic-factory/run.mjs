// Run Jacket via the wasm build:  node run.mjs part1.jkt < input.txt
import { readFileSync } from "node:fs";

const wasm = readFileSync(new URL("./build/jacket.wasm", import.meta.url));
const path = process.argv[2];
if (!path) { console.error("usage: node run.mjs program.jkt < input.txt"); process.exit(2); }
const src = readFileSync(path);
const input = readFileSync(0);
const name = Buffer.from(path + "\0");

let memory;
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_write: (ptr, len) => process.stdout.write(new Uint8Array(memory.buffer, ptr, len).slice()),
    host_fail: () => { throw Object.assign(new Error("jacket failed"), { jacket: true }); },
  },
});
memory = instance.exports.memory;
const { jacket_buffer, jacket_main } = instance.exports;

const ptr = jacket_buffer(src.length + input.length + name.length);
if (!ptr) throw new Error("program + input too large");
const mem = new Uint8Array(memory.buffer, ptr);
mem.set(src);
mem.set(input, src.length);
mem.set(name, src.length + input.length);
try {
  jacket_main(ptr + src.length + input.length, ptr, src.length, ptr + src.length, input.length);
} catch (e) {
  if (!e.jacket) throw e;
  process.exitCode = 1;
}
