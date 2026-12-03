// Compile TreeScript via the wasm build:
//   node treesc.mjs program.tree [-o out.gba] [-D name=value] < input.txt
import { readFileSync, writeFileSync } from "node:fs";

const args = process.argv.slice(2);
const o = args.indexOf("-o");
const out = o >= 0 ? args.splice(o, 2)[1] : null;
const defines = [];
for (let i = 0; i < args.length; i++) {
  if (!args[i].startsWith("-D")) continue;
  const d = args[i].length > 2 ? args.splice(i, 1)[0].slice(2) : args.splice(i, 2)[1];
  const [name, value = "1"] = d.split("=");
  defines.push([name, parseInt(value, 10)]);
  i--;
}
const srcPath = args[0];
const outPath = out ?? srcPath.replace(/\.[^./]*$/, "") + ".gba";

const wasm = readFileSync(new URL("./build/treesc.wasm", import.meta.url));
const src = readFileSync(srcPath);
const input = readFileSync(0);

let memory;
const bytes = (ptr, len) => new Uint8Array(memory.buffer, ptr, len).slice();
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_rom: (ptr, len) => writeFileSync(outPath, bytes(ptr, len)),
    host_err: (ptr, len) => process.stderr.write(bytes(ptr, len)),
    host_fail: () => { throw Object.assign(new Error("treesc failed"), { ts: true }); },
  },
});
memory = instance.exports.memory;
const { ts_buffer, ts_main, ts_define } = instance.exports;
for (const [name, value] of defines) {
  const b = Buffer.from(name), p = ts_buffer(b.length);
  new Uint8Array(memory.buffer, p).set(b);
  ts_define(p, b.length, value);
}

const ptr = ts_buffer(src.length + input.length);
if (!ptr) throw new Error("program + input too large");
new Uint8Array(memory.buffer, ptr).set(src);
new Uint8Array(memory.buffer, ptr + src.length).set(input);
try {
  ts_main(ptr, src.length, ptr + src.length, input.length);
} catch (e) {
  if (!e.ts) throw e;
  process.exitCode = 1;
}
