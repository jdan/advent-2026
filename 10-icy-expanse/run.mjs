// Run JOOP via the wasm build:  node run.mjs part1.joop < input.txt
//                               node run.mjs --diagram[=svg] part1.joop
import { readFileSync, writeSync } from "node:fs";

const MODES = { "--diagram": 1, "--diagram=text": 1, "--diagram=svg": 2 };
const args = process.argv.slice(2);
const mode = MODES[args[0]] ? MODES[args.shift()] : 0;
const path = args[0];
if (!path) { console.error("usage: node run.mjs [--diagram[=svg]] program.joop < input.txt"); process.exit(2); }

const wasm = readFileSync(new URL("./build/joop.wasm", import.meta.url));
const src = readFileSync(path);
const name = Buffer.from(path + "\0");

let memory;
const bytes = (ptr, len) => new Uint8Array(memory.buffer, ptr, len);
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_write: (ptr, len) => {
      for (let data = bytes(ptr, len); data.length;) {
        try { data = data.subarray(writeSync(1, data)); } catch (e) { if (e.code !== "EAGAIN") throw e; }
      }
    },
    host_fail: () => { throw Object.assign(new Error("joop failed"), { joop: true }); },
    host_read: (ptr, len, dst, cap) => {
      const path = Buffer.from(bytes(ptr, len)).toString();
      let data;
      try { data = readFileSync(path || 0); } catch { return -1; }
      if (data.length > cap) return -1;
      bytes(dst, data.length).set(data);
      return data.length;
    },
  },
});
memory = instance.exports.memory;
const { joop_buffer, joop_run } = instance.exports;

const ptr = joop_buffer(src.length + name.length);
if (!ptr) throw new Error("program too large");
bytes(ptr, src.length).set(src);
bytes(ptr + src.length, name.length).set(name);
try {
  joop_run(ptr + src.length, ptr, src.length, mode);
} catch (e) {
  if (!e.joop) throw e;
  process.exitCode = 1;
}
