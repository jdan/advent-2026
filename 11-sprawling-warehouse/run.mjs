// Run Jawk via the wasm build:  node run.mjs part1.jawk < input.txt
// It takes the native build's options: -F, -v, -e and input files.
import { readFileSync, writeSync } from "node:fs";

const args = process.argv.slice(2);
let sets = "", src, name = "-e";
while (args[0]?.startsWith("-") && args[0].length > 1) {
  const arg = args.shift(), value = arg.slice(2) || args.shift();
  if (!"Fve".includes(arg[1]) || value === undefined) usage();
  if (arg[1] === "F") sets += `FS=${value}\n`;
  if (arg[1] === "v") sets += `${value}\n`;
  if (arg[1] === "e") src = Buffer.from(value);
}
if (!src) src = readFileSync((name = args.shift() ?? usage()));
function usage() {
  console.error("usage: node run.mjs [-F separator] [-v name=value] program.jawk|-e 'program' [input...]");
  process.exit(2);
}

const wasm = readFileSync(new URL("./build/jawk.wasm", import.meta.url));
let memory;
const bytes = (ptr, len) => new Uint8Array(memory.buffer, ptr, len);
const { instance } = await WebAssembly.instantiate(wasm, {
  env: {
    host_write: (ptr, len) => {
      for (let data = bytes(ptr, len); data.length;) {
        try { data = data.subarray(writeSync(1, data)); } catch (e) { if (e.code !== "EAGAIN") throw e; }
      }
    },
    host_fail: () => { throw Object.assign(new Error("jawk failed"), { jawk: true }); },
    host_input: (dst, cap) => {
      const data = Buffer.concat((args.length ? args : [0]).map((f) => readFileSync(f)));
      if (data.length > cap) throw new Error("input too large");
      bytes(dst, data.length).set(data);
      return data.length;
    },
  },
});
memory = instance.exports.memory;
const { jawk_buffer, jawk_main } = instance.exports;

const parts = [Buffer.from(name + "\0"), src, Buffer.from(sets)];
let ptr = jawk_buffer(parts.reduce((n, p) => n + p.length, 0));
if (!ptr) throw new Error("program too large");
const at = parts.map((p) => { bytes(ptr, p.length).set(p); ptr += p.length; return ptr - p.length; });
try {
  jawk_main(at[0], at[1], src.length, at[2], parts[2].length);
} catch (e) {
  if (!e.jawk) throw e;
  process.exitCode = 1;
}
