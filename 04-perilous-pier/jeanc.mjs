// Compile a Jean paper via the wasm build:
//   node jeanc.mjs paper.tex [-o out.lean] < input.txt
import { readFileSync, writeFileSync } from "node:fs";

const args = process.argv.slice(2);
const o = args.indexOf("-o");
const outPath = o >= 0 ? args.splice(o, 2)[1] : null;
const texPath = args[0];
if (!texPath) { console.error("usage: node jeanc.mjs paper.tex [-o out.lean] < input.txt"); process.exit(2); }

const wasm = readFileSync(new URL("./build/jeanc.wasm", import.meta.url));
const tex = readFileSync(texPath);
const input = readFileSync(0);

let memory;
const bytes = (ptr, len) => new Uint8Array(memory.buffer, ptr, len).slice();
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_out: (ptr, len) => outPath ? writeFileSync(outPath, bytes(ptr, len)) : process.stdout.write(bytes(ptr, len)),
    host_err: (ptr, len) => process.stderr.write(bytes(ptr, len)),
    host_fail: () => { throw Object.assign(new Error("jeanc failed"), { jean: true }); },
  },
});
memory = instance.exports.memory;
const { jean_buffer, jean_name, jean_main } = instance.exports;

// The file name (for error messages) goes in first, NUL-terminated, at the
// end of the scratch space; then the paper and the input.
const name = Buffer.from(texPath + "\0");
const ptr = jean_buffer(tex.length + input.length + name.length);
if (!ptr) throw new Error("paper + input too large");
const view = new Uint8Array(memory.buffer, ptr);
view.set(tex);
view.set(input, tex.length);
view.set(name, tex.length + input.length);
jean_name(ptr + tex.length + input.length);
try {
  jean_main(ptr, tex.length, ptr + tex.length, input.length);
} catch (e) {
  if (!e.jean) throw e;
  process.exitCode = 1;
}
