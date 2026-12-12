// The wasm build of the compiler: node run.mjs program.luaj > program.core
// To compile and run a program with it:  LUAJC="node run.mjs" ./luaj part1.luaj < input
import { readFileSync, writeSync } from "node:fs";

const path = process.argv[2];
if (!path) { console.error("usage: node run.mjs program.luaj > program.core"); process.exit(2); }

const wasm = readFileSync(new URL("./build/luajc.wasm", import.meta.url));
const src = readFileSync(path);
const name = Buffer.from(path + "\0");

let memory;
const bytes = (ptr, len) => new Uint8Array(memory.buffer, ptr, len);
const write = (fd) => (ptr, len) => {
  for (let data = bytes(ptr, len); data.length;) {
    try { data = data.subarray(writeSync(fd, data)); } catch (e) { if (e.code !== "EAGAIN") throw e; }
  }
};
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_out: write(1),
    host_err: write(2),
    host_fail: () => { throw Object.assign(new Error("luajc failed"), { luaj: true }); },
  },
});
memory = instance.exports.memory;
const { luaj_buffer, luaj_main } = instance.exports;

const ptr = luaj_buffer(src.length + name.length);
if (!ptr) throw new Error("program too large");
bytes(ptr, src.length).set(src);
bytes(ptr + src.length, name.length).set(name);
try {
  luaj_main(ptr + src.length, ptr, src.length);
} catch (e) {
  if (!e.luaj) throw e;
  process.exitCode = 1;
}
