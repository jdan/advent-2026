// Put the editor in one HTML file, with the wasm inside it, so it opens
// straight from the disk:  node ide/build.mjs  ->  build/jratch.html
import { readFileSync, writeFileSync } from "node:fs";
const here = p => new URL(p, import.meta.url);
const read = p => readFileSync(here(p), "utf8");
const data =
  `const JRATCH_WASM = ${JSON.stringify(readFileSync(here("../build/jratch.wasm")).toString("base64"))};\n` +
  `const JRATCH_EXAMPLE = ${JSON.stringify(read("../part1.jr"))};\n` +
  `const JRATCH_EXAMPLE_INPUT = ${JSON.stringify(read("../test.in"))};`;
// (a function as the replacement, so "$&" in the code isn't special)
const html = read("index.html")
  .replace("/*CSS*/", () => read("editor.css"))
  .replace("/*DATA*/", () => data)
  .replace("/*CORE*/", () => read("core.js"))
  .replace("/*EDITOR*/", () => read("editor.js"));
writeFileSync(here("../build/jratch.html"), html);
console.log("build/jratch.html");
