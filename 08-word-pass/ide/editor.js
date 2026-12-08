// The Jratch editor: blocks you drag and drop, kept in step with the code.
//
// The program is the same JSON that the wasm's jratch_parse produces (see
// core.js). Everything you do with the blocks changes that, and the code
// panel shows it printed. Editing the code and applying it parses it back.
// The interpreter (the wasm build of src/jratch.c) runs in a worker, so a
// program that never stops can be stopped.
(async function () {
  "use strict";
  const core = window.JratchCore;
  const $ = s => document.querySelector(s);
  const enc = new TextEncoder(), dec = new TextDecoder();
  const wasmBytes = Uint8Array.from(atob(JRATCH_WASM), c => c.charCodeAt(0));

  // ------------------------------------------------------------ the wasm, for parsing

  let memory, chunks = [];
  const failure = {};
  const { instance } = await WebAssembly.instantiate(wasmBytes, {
    env: {
      host_write: (p, n) => chunks.push(new Uint8Array(memory.buffer, p, n).slice()),
      host_fail: () => { throw failure; },
    },
  });
  memory = instance.exports.memory;
  const W = instance.exports;
  function take() {
    const all = new Uint8Array(chunks.reduce((n, c) => n + c.length, 0));
    let i = 0; for (const c of chunks) { all.set(c, i); i += c.length; }
    chunks = [];
    return dec.decode(all);
  }
  // Text -> { program } or { error }.
  function parse(text) {
    const src = enc.encode(text), name = enc.encode("program.jr\0");
    const ptr = W.jratch_buffer(src.length + name.length);
    if (!ptr) return { error: "The program is too big." };
    new Uint8Array(memory.buffer, ptr).set(src);
    new Uint8Array(memory.buffer, ptr + src.length).set(name);
    try { W.jratch_parse(ptr + src.length, ptr, src.length); }
    catch (e) { if (e === failure) return { error: take().trim() }; throw e; }
    return { program: JSON.parse(take()) };
  }
  W.jratch_blocks();
  const SPECS = core.setSpecs(JSON.parse(take()));

  // ------------------------------------------------------------ the program

  let program = { scripts: [] };
  const clone = x => JSON.parse(JSON.stringify(x));
  const codeEl = $("#code");
  let dirty = false;   // the code panel has edits not yet applied

  function changed() {
    if (mode !== "idle") stopRun("Stopped: the program changed");
    if (!dirty) codeEl.value = core.print(program);
    localStorage.setItem("jratch.program", core.print(program));
  }

  // ------------------------------------------------------------ drawing blocks

  // Each drawn element that can be dragged or dropped onto, and what it is.
  let info = new Map(), paletteInfo = new Map(), reg = info;
  const note = (el, d) => { if (reg) reg.set(el, d); return el; };
  function el(tag, cls, text) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }
  const isExpr = b => b.lit != null || b.var != null || b.list != null || ["reporter", "boolean"].includes((core.specOf(b) || {}).shape);

  function field(cls, value, onchange, readonly) {
    const i = el("input", "slot " + cls);
    i.value = value;
    i.spellcheck = false;
    const size = () => { i.style.width = Math.max(cls.includes("note") ? 12 : 1.6, i.value.length + 1.2) + "ch"; };
    size();
    if (readonly) { i.readOnly = true; i.tabIndex = -1; i.style.pointerEvents = "none"; }
    else i.addEventListener("input", () => { size(); onchange(i.value); changed(); });
    return i;
  }

  function slotEl(b, k, slot, ctx) {
    b.args = b.args || [];
    const a = b.args[k];
    const ro = ctx.palette;
    if (slot === "v") {
      const v = a && a.var != null ? a.var : "x";
      return field("name", v, x => { b.args[k] = { var: x }; }, ro);
    }
    if (slot === "l") {
      const w = el("span", "listwrap");
      w.append("[", field("listname", a && a.list != null ? a.list : "things", x => { b.args[k] = { list: x }; }, ro), "]");
      return w;
    }
    if (a && a.lit == null) return exprEl(a, { kind: "arg", owner: b, k, slot }, ctx);
    if (slot === "b") return note(el("span", "empty-bool"), { kind: "slot", owner: b, k, slot });
    const f = field(slot === "n" ? "num" : "text", a ? a.lit : "", x => { b.args[k] = { lit: x }; }, ro);
    return note(f, { kind: "slot", owner: b, k, slot });
  }

  function rowOf(b, s, ctx, cls) {
    const row = el(cls || "span", "row");
    let k = 0;
    for (const p of s.parts) {
      if (typeof p === "string") row.append(el("span", "label", p));
      else row.append(slotEl(b, k++, p.slot, ctx));
    }
    return row;
  }

  function exprEl(a, place, ctx) {
    let e;
    if (a.var != null) {
      const param = ctx.params && ctx.params.includes(a.var);
      e = el("span", "block expr var " + (param ? "cat-myblocks" : "cat-variables"));
      e.append(field("name", a.var, x => { a.var = x; }, ctx.palette));
    } else {
      const s = core.specOf(a);
      e = el("span", `block expr ${s.shape} cat-${s.cat}`);
      e.append(...rowOf(a, s, ctx).childNodes);
    }
    return note(e, { ...place, block: a });
  }

  // While drawing the canvas, each statement in file order, as the
  // interpreter numbers them (its "sid"), to show which block is running.
  let counting = null, stmtEls = [];

  function stmtEl(b, arr, i, ctx) {
    if (isExpr(b)) { const e = exprEl(b, { kind: "loose", arr, i }, ctx); if (counting) counting.push(e); return e; }
    const sid = counting ? counting.push(null) - 1 : -1;
    const s = core.specOf(b);
    if (!s) return el("div", "block stmt", "?" + b.op);
    const d = el("div", `block stmt ${s.shape === "c-else" ? "c" : s.shape} cat-${s.cat}`);
    if (b.op === "comment") {
      d.classList.add("comment");
      const row = el("div", "row");
      row.append(el("span", "label", "//"), field("note", b.text || "", x => { b.text = x; }, ctx.palette));
      d.append(row);
    } else if (b.op === "define") {
      const row = el("div", "row");
      row.append(el("span", "label", "define"));
      let k = 0;
      for (const p of s.parts) {
        if (typeof p === "string") row.append(el("span", "label", p));
        else {
          const name = b.params[k++];
          const pill = el("span", "block expr var cat-myblocks param");
          pill.append(el("span", "label", name));
          row.append(note(pill, { kind: "param", name }));
        }
      }
      d.append(row);
    } else d.append(rowOf(b, s, ctx, "div"));
    if (s.shape === "c" || s.shape === "c-else") {
      const m = el("div", "mouth");
      m.append(stackEl(b.body = b.body || [], ctx));
      d.append(m);
      if (s.shape === "c-else") {
        const mid = el("div", "mid row"); mid.append(el("span", "label", "else"));
        const m2 = el("div", "mouth"); m2.append(stackEl(b.else = b.else || [], ctx));
        d.append(mid, m2);
      }
      d.append(el("div", "foot"));
    }
    if (sid >= 0) counting[sid] = d;
    return note(d, { kind: "stmt", arr, i, block: b });
  }

  function stackEl(arr, ctx, script) {
    const st = el("div", "stack");
    if (arr.length && arr[0].op === "define") ctx = { ...ctx, params: arr[0].params };
    arr.forEach((b, i) => st.append(stmtEl(b, arr, i, ctx)));
    return note(st, { kind: "stack", arr, script });
  }

  const canvas = $("#canvas");
  function render() {
    if (mode !== "idle") stopRun("Stopped: the program changed");
    canvas.textContent = "";
    info = reg = new Map();
    counting = [];
    let w = 0, h = 0;
    for (const sc of program.scripts) {
      const div = el("div", "script");
      div.style.left = sc.x + "px"; div.style.top = sc.y + "px";
      div.append(stackEl(sc.blocks, {}, sc));
      canvas.append(div);
      w = Math.max(w, sc.x + div.offsetWidth); h = Math.max(h, sc.y + div.offsetHeight);
    }
    stmtEls = counting; counting = null;
    canvas.style.width = Math.max(3000, w + 800) + "px";
    canvas.style.height = Math.max(3000, h + 800) + "px";
    renderMyBlocks();
  }

  // ------------------------------------------------------------ the palette

  const CATS = [
    ["events", "Events"], ["control", "Control"], ["looks", "Looks"], ["sensing", "Sensing"],
    ["operators", "Operators"], ["variables", "Variables"], ["lists", "Lists"], ["myblocks", "My Blocks"], ["notes", "Notes"],
  ];
  const DEFAULTS = {
    say: ["Hello!"], repeat: ["10"], for: [null, "1", "10"], change: [null, "1"], set: [null, "0"],
    join: ["apple", "banana"], letter: ["1", "world"], letters: ["2", "4", "world"], length: ["world"],
    contains: ["apple", "a"], eq: ["", "50"], lt: ["", "50"], gt: ["", "50"], round: [""],
    list_add: ["thing"], list_delete: ["1"], list_insert: ["thing", "1"], list_replace: ["1", null, "thing"],
    list_item: ["1"], list_contains: [null, "thing"],
  };
  function template(spec) {
    const b = { op: spec.op, args: [] };
    const d = DEFAULTS[spec.op] || [];
    let k = 0;
    for (const p of spec.parts) {
      if (typeof p === "string") continue;
      const v = d[k];
      b.args.push(p.slot === "v" ? { var: spec.op === "for" ? "i" : "x" } : p.slot === "l" ? { list: "things" } : p.slot === "b" ? null : { lit: v != null ? v : "" });
      k++;
    }
    if (spec.shape === "c" || spec.shape === "c-else") b.body = [];
    if (spec.shape === "c-else") b.else = [];
    return b;
  }

  const palette = $("#palette");
  const sections = {};
  function paletteItem(t) {
    const wrap = el("div", "item");
    reg = paletteInfo;
    const ctx = { palette: true };
    const e = isExpr(t) ? exprEl(t, { kind: "palette" }, ctx) : stmtEl(t, [t], 0, ctx);
    paletteInfo.set(e, { kind: "palette", template: t });
    reg = info;
    wrap.append(e);
    return wrap;
  }
  for (const [cat, title] of CATS) {
    const h = el("h2", "cat-" + cat, title);
    h.style.setProperty("--c", `var(--${cat})`);
    const sec = el("div");
    sections[cat] = sec;
    palette.append(h, sec);
    if (cat === "myblocks") continue;
    if (cat === "variables") sec.append(paletteItem({ var: "x" }));
    if (cat === "notes") sec.append(paletteItem({ op: "comment", text: "a note" }));
    for (const s of Object.values(SPECS)) if (s.cat === cat) sec.append(paletteItem(template(s)));
  }
  function renderMyBlocks() {
    const sec = sections.myblocks;
    sec.textContent = "";
    for (const [e, d] of paletteInfo) if (!palette.contains(e) || sec.contains(e)) paletteInfo.delete(e);
    const make = el("button", "make", "Make a block");
    make.onclick = makeBlock;
    sec.append(make);
    for (const sc of program.scripts) {
      const d = sc.blocks[0];
      if (d && d.op === "define") sec.append(paletteItem({ op: "call", spec: d.spec, args: d.params.map(() => ({ lit: "" })) }));
    }
  }
  function makeBlock() {
    const text = prompt("Name the new block, with its inputs in brackets:", "say hello to (who)");
    if (text == null) return;
    const d = core.parseDefine(text);
    if (!d) { status("A block's name is words, with inputs like (name) in brackets."); return; }
    if (program.scripts.some(s => s.blocks[0] && s.blocks[0].op === "define" && s.blocks[0].spec === d.spec)) { status("There's already a block called that."); return; }
    const ws = $("#workspace");
    program.scripts.push({ x: ws.scrollLeft + 60, y: ws.scrollTop + 60, blocks: [{ op: "define", spec: d.spec, params: d.params }] });
    render(); changed();
  }

  // ------------------------------------------------------------ dragging

  let drag = null;
  const ws = $("#workspace");

  document.addEventListener("pointerdown", e => {
    if (e.button !== 0 || e.target.closest("input, textarea, button")) return;
    const b = e.target.closest(".block");
    if (!b) return;
    const d = info.get(b) || paletteInfo.get(b);
    if (!d || d.kind === "stack") return;
    e.preventDefault();
    drag = { x0: e.clientX, y0: e.clientY, el: b, d, started: false };
  });
  document.addEventListener("pointermove", e => {
    if (!drag) return;
    if (!drag.started) {
      if (Math.hypot(e.clientX - drag.x0, e.clientY - drag.y0) < 4) return;
      begin(e);
    }
    move(e);
  });
  document.addEventListener("pointerup", e => {
    if (drag && drag.started) drop(e);
    drag = null;
  });

  const emptyFor = slot => (slot === "b" ? null : { lit: "" });

  function begin(e) {
    const r = drag.el.getBoundingClientRect();
    drag.offX = drag.x0 - r.left; drag.offY = drag.y0 - r.top;   // where it was grabbed
    drag.started = true;
    const d = drag.d;
    let payload;
    if (d.kind === "palette") payload = isExpr(d.template) ? { expr: clone(d.template) } : { stack: [clone(d.template)] };
    else if (d.kind === "param") payload = { expr: { var: d.name } };
    else if (d.kind === "arg") { d.owner.args[d.k] = emptyFor(d.slot); payload = { expr: d.block }; }
    else if (d.kind === "loose") { d.arr.splice(d.i, 1); payload = { expr: d.block }; }
    else payload = { stack: d.arr.splice(d.i) };   // the block, and everything below it
    program.scripts = program.scripts.filter(s => s.blocks.length);
    drag.payload = payload;
    render();

    reg = null;
    const g = el("div", "dragging");
    g.append(payload.stack ? stackEl(payload.stack, {}) : exprEl(payload.expr, {}, {}));
    reg = info;
    canvas.append(g);
    drag.ghost = g;
    drag.line = el("div", "insert-line");
  }

  function canvasPoint(cx, cy) {
    const r = canvas.getBoundingClientRect();
    return { x: cx - r.left, y: cy - r.top };
  }

  function move(e) {
    const p = canvasPoint(e.clientX - drag.offX, e.clientY - drag.offY);
    drag.ghost.style.left = p.x + "px"; drag.ghost.style.top = p.y + "px";
    palette.classList.toggle("trash", overPalette(e));
    const old = drag.target;
    drag.target = overPalette(e) ? null : drag.payload.stack ? stackTarget(drag.ghost) : slotTarget(drag.ghost);
    if (old && old.el) old.el.classList.remove("drop-hover");
    drag.line.remove();
    const t = drag.target;
    if (t && t.el) t.el.classList.add("drop-hover");
    if (t && t.line) {
      const q = canvasPoint(t.line.x, t.line.y);
      drag.line.style.left = q.x + "px"; drag.line.style.top = q.y - 2 + "px";
      canvas.append(drag.line);
    }
    // scroll the workspace when dragging near its edge
    const wr = ws.getBoundingClientRect();
    if (e.clientX > wr.right - 30) ws.scrollLeft += 12;
    if (e.clientY > wr.bottom - 30) ws.scrollTop += 12;
    if (e.clientX < wr.left + 30 && e.clientX > wr.left) ws.scrollLeft -= 12;
    if (e.clientY < wr.top + 30) ws.scrollTop -= 12;
  }

  const overPalette = e => { const r = palette.getBoundingClientRect(); return e.clientX < r.right && e.clientX >= r.left && e.clientY >= r.top; };
  const shapeOf = b => (core.specOf(b) || {}).shape;

  // Where a dragged stack would snap: below a block, into a C block's mouth,
  // or on top of a script.
  function stackTarget(g) {
    const gr = g.getBoundingClientRect();
    const blocks = drag.payload.stack;
    const first = blocks[0], last = blocks[blocks.length - 1];
    const hat = shapeOf(first) === "hat", cap = shapeOf(last) === "cap";
    let best = null, bestD = 48;
    const consider = (x, y, gx, gy, t) => {
      const dist = Math.hypot(x - gx, y - gy);
      if (dist < bestD) { bestD = dist; best = t; }
    };
    for (const [e, d] of info) {
      if (d.kind !== "stack" || !canvas.contains(e) || drag.ghost.contains(e)) continue;
      const kids = [...e.children];
      const top = !!d.script;
      if (top && !kids.length) continue;
      if (!top && !hat) {   // the top of a mouth
        const r = e.getBoundingClientRect();
        if (!cap || !d.arr.length) consider(r.left, r.top, gr.left, gr.top, { arr: d.arr, at: 0, line: { x: r.left, y: r.top } });
      }
      if (top && !(d.arr[0] && shapeOf(d.arr[0]) === "hat") && !cap) {   // on top of a script
        const r = e.getBoundingClientRect();
        consider(r.left, r.top, gr.left, gr.bottom, { arr: d.arr, at: 0, script: d.script, above: gr.height, line: { x: r.left, y: r.top } });
      }
      if (hat) continue;
      kids.forEach((k, i) => {
        const b = d.arr[i];
        if (!b || isExpr(b) || shapeOf(b) === "cap") return;
        if (cap && i + 1 < d.arr.length) return;
        const r = k.getBoundingClientRect();
        consider(r.left, r.bottom, gr.left, gr.top, { arr: d.arr, at: i + 1, line: { x: r.left, y: r.bottom } });
      });
    }
    return best;
  }

  // The empty slot under the left end of a dragged reporter.
  function slotTarget(g) {
    const gr = g.getBoundingClientRect();
    const x = gr.left + 6, y = gr.top + gr.height / 2;
    const bool = shapeOf(drag.payload.expr) === "boolean";
    let best = null, area = Infinity;
    for (const [e, d] of info) {
      if (d.kind !== "slot" || !canvas.contains(e) || drag.ghost.contains(e)) continue;
      if (d.slot === "b" && !bool) continue;
      const r = e.getBoundingClientRect();
      if (x >= r.left - 8 && x <= r.right + 4 && y >= r.top - 6 && y <= r.bottom + 6 && r.width * r.height < area) {
        area = r.width * r.height;
        best = { el: e, owner: d.owner, k: d.k };
      }
    }
    return best;
  }

  function drop(e) {
    const { ghost, payload, target } = drag;
    const at = { x: parseFloat(ghost.style.left), y: parseFloat(ghost.style.top) };
    ghost.remove(); drag.line.remove();
    palette.classList.remove("trash");
    if (!overPalette(e)) {
      if (target && target.owner) target.owner.args[target.k] = payload.expr;
      else if (target) {
        target.arr.splice(target.at, 0, ...payload.stack);
        if (target.script) { target.script.x = Math.max(0, at.x); target.script.y = Math.max(0, at.y); }
      } else {
        program.scripts.push({ x: Math.max(0, Math.round(at.x)), y: Math.max(0, Math.round(at.y)), blocks: payload.stack || [payload.expr] });
      }
    }
    render(); changed();
  }

  // ------------------------------------------------------------ code, running, files

  const errEl = $("#code-error"), applyBtn = $("#apply");
  function setDirty(v) { dirty = v; codeEl.classList.toggle("dirty", v); applyBtn.hidden = !v; }
  codeEl.addEventListener("input", () => setDirty(true));
  function apply() {
    const r = parse(codeEl.value);
    if (r.error) { errEl.textContent = r.error; return false; }
    errEl.textContent = "";
    program = r.program;
    setDirty(false);
    render(); changed();
    return true;
  }
  applyBtn.onclick = apply;
  codeEl.addEventListener("keydown", e => {
    if ((e.metaKey || e.ctrlKey) && e.key === "s") { e.preventDefault(); apply(); }
    if (e.key === "Tab") { e.preventDefault(); document.execCommand("insertText", false, "  "); }
  });

  function status(s) { $("#status").textContent = s; }

  // The interpreter runs in a worker, so Stop can always stop it. It can run
  // a program all at once, or a few blocks at a time (jratch_next), pausing
  // before the next block: that's how Step and Animate work.
  const workerSrc = `
    let X, mem, out = [];
    const fail = {}, enc = new TextEncoder(), dec = new TextDecoder();
    function take() {
      const all = new Uint8Array(out.reduce((n, c) => n + c.length, 0));
      let i = 0; for (const c of out) { all.set(c, i); i += c.length; }
      out = [];
      return dec.decode(all);
    }
    onmessage = async e => {
      const m = e.data;
      if (!X) {
        X = (await WebAssembly.instantiate(m.wasm, { env: {
          host_write: (p, n) => out.push(new Uint8Array(mem.buffer, p, n).slice()),
          host_fail: () => { throw fail; } } })).instance.exports;
        mem = X.memory;
      }
      let next = -1, failed = false;
      try {
        if (m.src != null) {
          const s = enc.encode(m.src), i = enc.encode(m.input), name = enc.encode("program.jr\\0");
          const ptr = X.jratch_buffer(s.length + i.length + name.length);
          if (!ptr) throw new Error("The program and its input are too big.");
          const b = new Uint8Array(mem.buffer, ptr);
          b.set(s); b.set(i, s.length); b.set(name, s.length + i.length);
          X.jratch_begin(ptr + s.length + i.length, ptr, s.length, ptr + s.length, i.length);
        }
        if (m.n < 0) { while ((next = X.jratch_next(1 << 30)) >= 0) {} }
        else next = X.jratch_next(m.n);
      } catch (err) {
        if (err !== fail) out.push(enc.encode(String(err.message || err) + "\\n"));
        failed = true;
        next = X.jratch_now();
      }
      const text = take();
      let state = null;
      try { X.jratch_vars(); state = JSON.parse(take()); } catch (err) { out = []; }
      postMessage({ text, next, failed, state });
    };`;

  // idle; running (all at once); animating; paused (between steps)
  let mode = "idle", busy = false, worker = null, started = 0, lit = null, timer = 0;
  const outEl = $("#output"), varsEl = $("#vars");
  function newWorker() {
    worker = new Worker(URL.createObjectURL(new Blob([workerSrc], { type: "text/javascript" })));
    worker.onmessage = e => reply(e.data);
  }
  newWorker();
  function send(m) { busy = true; worker.postMessage({ wasm: wasmBytes, ...m }); }
  function setMode(m) {
    mode = m;
    document.body.dataset.mode = m;
  }

  function highlight(sid, cls) {
    if (lit) lit.classList.remove("running", "errored");
    lit = sid >= 0 ? stmtEls[sid] : null;
    if (!lit) return;
    lit.classList.add(cls);
    const r = lit.getBoundingClientRect(), wr = ws.getBoundingClientRect();
    if (r.top < wr.top || r.top + 30 > wr.bottom || r.left < wr.left || r.left + 60 > wr.right)
      lit.scrollIntoView({ block: "center", inline: "nearest" });
  }

  function showVars(st) {
    if (!st) return;
    const rows = [];
    const row = (k, v, cls) => { const r = el("div", "var " + (cls || "")); r.append(el("span", "k", k), el("span", "v", v)); rows.push(r); };
    if (st.inputs.length) { rows.push(el("div", "group", "inputs of the block running")); for (const [k, v] of st.inputs) row(k, v, "input"); }
    if (st.vars.length) rows.push(el("div", "group", "variables"));
    for (const [k, v] of st.vars) row(k, v);
    for (const [k, n, items] of st.lists) row(`[${k}]`, `${n} item${n === 1 ? "" : "s"}: ` + items.join(", ") + (n > items.length ? ", …" : ""));
    row("answer", st.answer, "answer");
    varsEl.replaceChildren(...rows);
  }

  const secs = () => ((performance.now() - started) / 1000).toFixed(2) + " s";
  function reply(r) {
    busy = false;
    if (mode === "idle") return;
    outEl.textContent += r.text;
    outEl.scrollTop = outEl.scrollHeight;
    showVars(r.state);
    if (r.failed || r.next < 0) {
      highlight(r.failed ? r.next : -1, "errored");
      outEl.classList.toggle("failed", r.failed);
      status((r.failed ? "Stopped with an error" : "Done") + " in " + secs());
      setMode("idle");
      return;
    }
    highlight(r.next, "running");
    if (mode === "running") send({ n: -1 });
    else if (mode === "animating") { const { delay } = speed(); timer = setTimeout(tick, delay); }
    else status("Paused. Step runs the highlighted block.");
  }
  function tick() { timer = 0; if (mode === "animating" && !busy) send({ n: speed().n }); }

  // The slider goes from 1 to 10,000 blocks a second.
  function speed() {
    const perSec = Math.round(10 ** ($("#speed").value / 25));
    return perSec <= 60 ? { perSec, n: 1, delay: 1000 / perSec } : { perSec, n: Math.round(perSec / 60), delay: 1000 / 60 };
  }
  const showSpeed = () => { $("#speed-label").textContent = speed().perSec.toLocaleString() + "/s"; };
  $("#speed").addEventListener("input", showSpeed);
  showSpeed();

  // Start the program; first = how many blocks to run before pausing (-1: all).
  function start(m, first) {
    if (dirty && !apply()) { status("Fix the code first."); return; }
    stopRun();
    outEl.textContent = ""; outEl.classList.remove("failed");
    started = performance.now();
    setMode(m);
    status(m === "running" ? "Running…" : m === "animating" ? "Animating…" : "Paused at the first block.");
    send({ src: core.print(program), input: $("#input").value, n: first });
  }
  function stopRun(why) {
    if (mode === "idle" && !busy) { highlight(-1); return; }
    if (timer) clearTimeout(timer), timer = 0;
    if (busy) { worker.terminate(); newWorker(); busy = false; }
    setMode("idle");
    highlight(-1);
    if (why) status(why);
  }
  function run() {
    if (mode === "paused" || mode === "animating") { if (timer) clearTimeout(timer), timer = 0; setMode("running"); status("Running…"); if (!busy) send({ n: -1 }); }
    else if (mode === "idle") start("running", -1);
  }
  function animate() {
    if (mode === "paused") { setMode("animating"); status("Animating…"); tick(); }
    else if (mode === "animating") { setMode("paused"); status("Paused. Step runs the highlighted block."); }
    else if (mode === "idle") start("animating", 0);
  }
  function step() {
    if (mode === "animating") { if (timer) clearTimeout(timer), timer = 0; setMode("paused"); status("Paused. Step runs the highlighted block."); }
    else if (mode === "paused") { if (!busy) { status("Stepping…"); send({ n: 1 }); } }
    else if (mode === "idle") start("paused", 0);
  }
  $("#run").onclick = run;
  $("#animate").onclick = animate;
  $("#step").onclick = step;
  $("#stop").onclick = () => { if (mode !== "idle") stopRun("Stopped"); };
  document.addEventListener("keydown", e => {
    if ((e.metaKey || e.ctrlKey) && e.key === "Enter") { e.preventDefault(); run(); }
    if (e.key === "F10") { e.preventDefault(); step(); }
  });

  const inputEl = $("#input");
  inputEl.value = localStorage.getItem("jratch.input") ?? JRATCH_EXAMPLE_INPUT;
  inputEl.addEventListener("input", () => localStorage.setItem("jratch.input", inputEl.value));

  let fileName = "program.jr";
  $("#save").onclick = () => {
    const a = el("a");
    a.href = URL.createObjectURL(new Blob([core.print(program)], { type: "text/plain" }));
    a.download = fileName;
    a.click();
  };
  $("#open").onclick = () => $("#file").click();
  $("#file").onchange = async e => {
    const f = e.target.files[0];
    if (!f) return;
    fileName = f.name;
    codeEl.value = await f.text();
    if (apply()) status("Opened " + f.name);
    e.target.value = "";
  };
  $("#new").onclick = () => {
    if (!confirm("Start a new program? The current one will be lost unless you've saved it.")) return;
    program = { scripts: [{ x: 40, y: 40, blocks: [{ op: "when_run", args: [] }] }] };
    fileName = "program.jr";
    setDirty(false); render(); changed();
  };

  // ------------------------------------------------------------ start

  const saved = localStorage.getItem("jratch.program");
  const first = (saved && parse(saved).program) || parse(JRATCH_EXAMPLE).program;
  program = first;
  render(); changed();
  status("Ready");
})();
