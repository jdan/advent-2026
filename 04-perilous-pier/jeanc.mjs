// Compile a Jean paper via the wasm build, with the same flags as build/jeanc:
//   node jeanc.mjs [--library] paper.tex [-o out.lean] < input.txt
//   node jeanc.mjs --prelude [-o Jean.lean]
import { readFileSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";

const args = process.argv.slice(2);
const flag = (f) => { const i = args.indexOf(f); return i >= 0 ? (args.splice(i, 1), true) : false; };
const o = args.indexOf("-o");
const outPath = o >= 0 ? args.splice(o, 2)[1] : null;
const library = flag("--library"), prelude = flag("--prelude");
const texPath = args[0];
if (!texPath && !prelude) {
  console.error("usage: node jeanc.mjs [--library] paper.tex [-o out.lean] < input.txt\n       node jeanc.mjs --prelude [-o Jean.lean]");
  process.exit(2);
}

const wasm = readFileSync(new URL("./build/jeanc.wasm", import.meta.url));
const tex = prelude ? Buffer.alloc(0) : readFileSync(texPath);
const input = prelude || library ? Buffer.alloc(0) : readFileSync(0);
const out = [];

let memory;
const bytes = (ptr, len) => new Uint8Array(memory.buffer, ptr, len).slice();
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_out: (ptr, len) => out.push(bytes(ptr, len)),
    host_err: (ptr, len) => process.stderr.write(bytes(ptr, len)),
    host_fail: () => { throw Object.assign(new Error("jeanc failed"), { jean: true }); },
    host_read: (ptr, len, dst, cap) => {
      const name = Buffer.from(bytes(ptr, len)).toString();
      let data;
      try { data = readFileSync(join(dirname(texPath), name)); } catch { return -1; }
      if (data.length > cap) return -1;
      new Uint8Array(memory.buffer, dst, data.length).set(data);
      return data.length;
    },
  },
});
memory = instance.exports.memory;
const { jean_buffer, jean_name, jean_main, jean_prelude } = instance.exports;
const done = () => {
  const all = Buffer.concat(out);
  if (outPath) writeFileSync(outPath, all); else process.stdout.write(all);
};
if (prelude) { jean_prelude(); done(); process.exit(0); }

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
  jean_main(ptr, tex.length, ptr + tex.length, input.length, library ? 1 : 0);
  done();
} catch (e) {
  if (!e.jean) throw e;
  process.exitCode = 1;
}
