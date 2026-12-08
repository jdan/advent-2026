// Jratch's blocks as text: the printer, shared by the editor and the tests.
//
// A program is { scripts: [{ x, y, blocks: [block, ...] }] }, the same JSON
// that `jratch --json` (and the wasm's jratch_parse) produces. A block is
//   { op, args: [...], body: [...], else: [...] }
//   { op: "call", spec: "char at %s", args: [...] }      a custom block
//   { op: "define", spec: "char at %s", params: ["p"] }
//   { op: "comment", text: "..." }
// and an argument is a block, { lit: "5" }, { var: "x" }, { list: "L" } or
// null (an empty true-or-false slot).
(function (root) {
  "use strict";

  let SPECS = {};   // op -> { op, shape, cat, spec, parts }

  // "letter %n of %s" -> ["letter", {slot:"n"}, "of", {slot:"s"}]
  function parts(spec) {
    return spec.split(" ").filter(Boolean).map(w => (/^%[nsbvl]$/.test(w) ? { slot: w[1] } : w));
  }

  function setSpecs(list) {
    SPECS = {};
    for (const s of list) SPECS[s.op] = { ...s, parts: parts(s.spec) };
    return SPECS;
  }

  function specOf(b) {
    if (b.op === "call") return { op: "call", shape: "stack", cat: "myblocks", spec: b.spec, parts: parts(b.spec) };
    if (b.op === "define") return { op: "define", shape: "hat", cat: "myblocks", spec: b.spec, parts: parts(b.spec) };
    if (b.op === "comment") return { op: "comment", shape: "stack", cat: "notes", spec: "", parts: [] };
    return SPECS[b.op];
  }

  const isNumber = s => /^-?(\d+(\.\d+)?|\.\d+)([eE][-+]?\d+)?$/.test(s);
  const isName = s => /^[A-Za-z_][A-Za-z0-9_]*$/.test(s);
  function name(s) {
    s = String(s || "").replace(/[^A-Za-z0-9_]/g, "_");
    return isName(s) ? s : "_" + s;
  }
  function quote(s) {
    return '"' + String(s).replace(/\\/g, "\\\\").replace(/"/g, '\\"').replace(/\n/g, "\\n").replace(/\t/g, "\\t") + '"';
  }

  // The text of a block's own line: its spec, with the slots filled in.
  function fill(spec, args) {
    let i = 0;
    return spec.parts.map(p => (typeof p === "string" ? p : arg(args[i++], p.slot))).join(" ");
  }

  function arg(a, slot) {
    if (a == null) return slot === "b" ? "<>" : '""';
    if (slot === "v") return name(a.var != null ? a.var : a.lit);
    if (slot === "l") return "[" + name(a.list != null ? a.list : a.lit) + "]";
    if (a.lit != null) return isNumber(a.lit) && !a.quoted ? a.lit : quote(a.lit);
    if (a.var != null) return name(a.var);
    if (a.list != null) return "[" + name(a.list) + "]";
    const s = specOf(a);
    if (s.parts.length === 1 && typeof s.parts[0] === "string") return s.parts[0];   // answer
    return reporter(a);
  }

  function reporter(b) {
    const s = specOf(b);
    const inner = fill(s, b.args || []);
    return s.shape === "boolean" ? "<" + inner + ">" : "(" + inner + ")";
  }

  function defineLine(b) {
    let i = 0;
    return "define " + parts(b.spec).map(p => (typeof p === "string" ? p : "(" + name(b.params[i++]) + ")")).join(" ");
  }

  function stack(blocks, depth, out) {
    const ind = "  ".repeat(depth);
    for (const b of blocks) {
      if (b.op === "comment") { out.push(ind + "// " + String(b.text || "").replace(/\n/g, " ")); continue; }
      if (b.op === "define") { out.push(ind + defineLine(b)); continue; }
      if (b.lit != null || b.var != null || b.list != null) { out.push(ind + "(" + arg(b, "s") + ")"); continue; }
      const s = specOf(b);
      if (s.shape === "reporter" || s.shape === "boolean") { out.push(ind + reporter(b)); continue; }
      out.push(ind + fill(s, b.args || []));
      if (s.shape === "c" || s.shape === "c-else") {
        stack(b.body || [], depth + 1, out);
        if (s.shape === "c-else") { out.push(ind + "else"); stack(b.else || [], depth + 1, out); }
        out.push(ind + "end");
      }
    }
  }

  function print(program) {
    return program.scripts
      .filter(s => s.blocks.length)
      .map(s => {
        const out = ["@ " + Math.round(s.x) + " " + Math.round(s.y)];
        stack(s.blocks, 0, out);
        return out.join("\n") + "\n";
      })
      .join("\n");
  }

  // "char at (p)" -> { spec: "char at %s", params: ["p"] }, or null.
  function parseDefine(text) {
    const words = String(text).trim().split(/\s+/).filter(Boolean);
    const params = [], out = [];
    for (const w of words) {
      const m = /^\((.*)\)$/.exec(w);
      if (m) { if (!isName(m[1])) return null; params.push(m[1]); out.push("%s"); }
      else if (isName(w)) out.push(w);
      else return null;
    }
    if (!out.length || out[0] === "%s") return null;
    return { spec: out.join(" "), params };
  }

  const api = { setSpecs, specOf, parts, print, reporter, parseDefine, isNumber, isName, name };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.JratchCore = api;
})(this);
