// Check that text -> blocks -> text gives the text back:
//   node roundtrip.mjs part1.jr
// It parses with the wasm build (as the editor does) and prints with
// ide/core.js (as the editor does).
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
const core = createRequire(import.meta.url)("./ide/core.js");

const wasm = readFileSync(new URL("./build/jratch.wasm", import.meta.url));
let memory, out = [];
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_write: (p, n) => out.push(Buffer.from(new Uint8Array(memory.buffer, p, n))),
    host_fail: () => { throw Object.assign(new Error("jratch failed"), { jratch: true }); },
  },
});
memory = instance.exports.memory;
const { jratch_buffer, jratch_parse, jratch_blocks } = instance.exports;
const take = () => { const s = Buffer.concat(out).toString(); out = []; return s; };

jratch_blocks();
core.setSpecs(JSON.parse(take()));

function parse(text) {
  const src = Buffer.from(text), name = Buffer.from("roundtrip\0");
  const ptr = jratch_buffer(src.length + name.length);
  new Uint8Array(memory.buffer, ptr).set(src);
  new Uint8Array(memory.buffer, ptr + src.length).set(name);
  try { jratch_parse(ptr + src.length, ptr, src.length); }
  catch (e) { if (e.jratch) throw new Error(take()); throw e; }
  return JSON.parse(take());
}

let failed = 0;
for (const path of process.argv.slice(2)) {
  const text = readFileSync(path, "utf8");
  const once = core.print(parse(text));
  const twice = core.print(parse(once));
  if (once !== twice) { console.log(`${path}: printing isn't stable`); failed++; }
  else if (once !== text) {
    console.log(`${path}: prints differently from the file:`);
    const a = text.split("\n"), b = once.split("\n");
    for (let i = 0; i < Math.max(a.length, b.length); i++) if (a[i] !== b[i]) { console.log(`  ${i + 1}: ${JSON.stringify(a[i])}\n  ${i + 1}: ${JSON.stringify(b[i])}`); break; }
    failed++;
  } else console.log(`${path}: ok`);
}
process.exitCode = failed ? 1 : 0;
