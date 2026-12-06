// Run Jalltalk via the wasm build:  node run.mjs part1.jal < input.txt
import { readFileSync } from "node:fs";

const wasm = readFileSync(new URL("./build/jalltalk.wasm", import.meta.url));
const path = process.argv[2];
if (!path) { console.error("usage: node run.mjs program.jal < input.txt"); process.exit(2); }
const src = readFileSync(path);
const input = readFileSync(0);
const name = Buffer.from(path + "\0");

let memory;
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_write: (ptr, len) => process.stdout.write(new Uint8Array(memory.buffer, ptr, len).slice()),
    host_fail: () => { throw Object.assign(new Error("jalltalk failed"), { jalltalk: true }); },
    host_read: (ptr, len, dst, cap) => {
      const path = Buffer.from(new Uint8Array(memory.buffer, ptr, len)).toString();
      let data;
      try { data = readFileSync(path); } catch { return -1; }
      if (data.length > cap) return -1;
      new Uint8Array(memory.buffer, dst, data.length).set(data);
      return data.length;
    },
  },
});
memory = instance.exports.memory;
const { jalltalk_buffer, jalltalk_main } = instance.exports;

const ptr = jalltalk_buffer(src.length + input.length + name.length);
if (!ptr) throw new Error("program + input too large");
const mem = new Uint8Array(memory.buffer, ptr);
mem.set(src);
mem.set(input, src.length);
mem.set(name, src.length + input.length);
try {
  jalltalk_main(ptr + src.length + input.length, ptr, src.length, ptr + src.length, input.length);
} catch (e) {
  if (!e.jalltalk) throw e;
  process.exitCode = 1;
}
