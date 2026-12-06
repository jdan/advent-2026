# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this repo is

Advent of Code 2026 solutions, where **each day is its own small programming language**. A day directory (`NN-puzzle-name/`, e.g. `01-dusty-shed/`) contains:

- an interpreter or compiler written in C
- a `README.md` documenting the language's features
- the solutions, written in that language: `part1.<ext>` and `part2.<ext>`
- `test.in`, the example input from the puzzle text

The user's priorities are **fast compile times** and **portability (wasm output)**. A new day should keep both.

Add each new day to the table in the root `README.md`. Real puzzle inputs (`input.txt`) are gitignored, because Advent of Code asks that inputs not be shared. Never commit one.

## Commands (run inside a day directory)

```sh
make                # native build -> build/arl
make wasm           # build/arl.wasm
make clean

./build/arl part1.arl < test.in       # puzzle's example; check against the expected answer in the puzzle text
pbpaste | ./build/arl part1.arl       # real input: the user copies it to the clipboard
pbpaste | node run.mjs part1.arl      # same, via the wasm build
```

There is no test suite. To verify a change, check the example answer and confirm that native and wasm print identical output for the same program.

The wasm toolchain is Homebrew `llvm` (clang with the wasm32 target) plus Homebrew `lld` (for `wasm-ld`). The Makefile puts `/opt/homebrew/opt/lld/bin` on `PATH` for the wasm rule. There is no WASI SDK and no emscripten.

## Architecture pattern (established in 01-dusty-shed)

The interpreter core in `src/<lang>.c` is **freestanding C with no libc**:

- memory comes from a static bump arena that is never freed
- it does its own number formatting and UTF-8 decoding
- it talks to the outside world only through three host functions declared in `src/<lang>.h`: `plat_write`, `plat_input` and `plat_fail` (noreturn)

There are two hosts:

- `src/main.c` is the native CLI. It uses stdio, and the program file is argv[1].
- `src/wasm.c` targets wasm with no WASI. It imports `env.host_write` and `env.host_fail` (the JS host throws to unwind), and exports `arl_buffer(n)` for scratch space and `arl_main(src, srclen, in, inlen)`. It also defines `memset`, `memcpy` and `memmove`, because clang may emit calls to them. `run.mjs` is the Node embedder.

Errors print `エラー (line N): …` through `plat_write`, then call `plat_fail` (exit 1 natively).

**Don't recurse in C for user-level calls.** V8's native call stack is small, so a recursive `exec` overflows in wasm after only about 700 levels. Day 2 hit this. Use an explicit return stack instead, as `02-fulminating-farmland/src/nl.c` does.

### アレイラング (day 1) specifics

These are the implementation details that the README doesn't spell out:

- The parser evaluates while it parses, using recursive descent: `expr := verb [adv] expr | name ハ expr | noun [verb expr]`. That recursion produces APL-style right-to-left semantics.
- At top level, a statement is printed unless it is an assignment. Assignment is detected by saving and restoring the `Lexer` struct for one-token lookahead.
- Katakana tokens are primitives and runs of hiragana are names. The lexer maps fullwidth ASCII (U+FF01–FF5E) to plain ASCII.
- Adding a verb means:
  1. add its codepoint to the `K_*` enum and to `is_verb`
  2. handle it in `apply1` and/or `apply2`
  3. if it is element-wise, add it to `pervasive()` and `scalar2()`; this also makes it usable with the `ー`/`ヽ` adverbs
  4. document it in the day's README table

### NINELIVES (day 2) specifics

- Source is compiled in one pass into a flat `code[]` array of ops, then run by a single non-recursive `exec` loop. `[ … ]` compiles to `OP_QUOTE` (which jumps past the body), and `: name … ;` compiles to `OP_JMP` over its body.
- `loop` and `times` are return-stack frame kinds (`F_LOOP`, `F_TIMES`) that re-enter their body when `OP_END` is reached.
- Primitives are listed once in the `PRIMS(X)` X-macro, which generates both the enum and the name table. Adding a word means adding an entry there and a `case` in `prim()`.
- Calls to user-defined words are resolved at run time through `defs[]`, so forward references work.

### TreeScript (day 3) specifics

TreeScript is a compiler, not an interpreter. `treesc prog.tree < input` writes a `.gba` ROM with the input embedded. The host interface differs from days 1–2: `plat_rom`, `plat_err` and `plat_fail`, and `ts_compile(name, src, len, input, len)`.

- **Running and verifying.** Use `node run.mjs prog.gba`. It launches mGBA (`/opt/homebrew/opt/mgba/bin/mgba`, installed via Homebrew) with `-C logToStdout=1 -l 24`, echoes the program's prints, and exits when the ROM logs `treescript:done`. The prints come from the mGBA debug registers at `0x04FFF600`. The mGBA window briefly appears on the user's screen. Use log mask `24`: a mask of `0x48` printed nothing.
- **Generated code must stay position-independent.** Use relative BLs and PC-relative literals, with absolute addresses only for ROM data, IWRAM and IO. The boot code copies it into IWRAM.
- **Boot must jump to ROM by absolute address.** A purely PC-relative boot made mGBA treat a small ROM as a multiboot image, running it from EWRAM, where the heap lives.
- **Most of the runtime is TreeScript** in `src/prelude.tree`, embedded via `xxd -i` into `build/prelude.h`. Only `print`, `peek*`, `poke*` and `input` are compiler built-ins.
- **Thumb encodings are hand-written** next to comments naming the instruction. Short branch offsets are relative to the instruction address + 4.
- **`part1.tree` and `part2.tree` are interactive** (A = solve, B = watch), so a plain build never finishes under `run.mjs`. To get the answer in the terminal, use `pbpaste | ./build/treesc part2.tree -D autoplay=1 && node run.mjs part2.gba`. To test it unattended, build with `-D autoplay=1` (solve), `2` (watch, with screenshots), `3` (watch, skipped) or `4` (a screenshot every step). The program reads these with `option("autoplay")`. To regenerate the README animation, run `./record.sh <map> screenshots/watch.gif` (add `part2.tree` as a third argument for `watch2.gif`), which uses mode 4 plus ffmpeg.
- **`run.mjs` runs mGBA unthrottled** (`audioSync=0`, `videoSync=0`), so long searches finish in seconds of wall time while `millis()` still reports GBA time. `REALTIME=1` turns that off. Part 2's A solve is a bitset search (32 columns per word, `peek32` plus `popcount`); B is the plain one-candidate-at-a-time loop. Check both against a brute-force reference on random grids, including widths that aren't multiples of 32.
- **Screenshots:** `screenshot()` dumps the screen through the debug log. `run.mjs` saves it as `<rom>-shotN.png`. Look at the PNGs to check graphics changes.
- **`.gba` and `.sav` files** (mGBA writes a `.sav` next to any ROM it runs) are gitignored. The `.gba` files contain puzzle input. `screenshots/` holds only the example maps from the puzzle text.

### Jean (day 4) specifics

Jean is a compiler from a LaTeX paper (`part1.tex`) to Lean 4. Use `./jean paper.tex < input` to run it, not `jeanc` directly: the script compiles, runs `lean -DwarningAsError=true`, audits axioms, and prints the answer. The host interface is `plat_out`, `plat_err`, `plat_fail` and `plat_read` (for cited papers), and `jean_compile(name, tex, len, input, len, library)`.

- **Each paper is a Lean module.** `part2.tex` becomes `Part2.lean` (namespace `Part2`), importing `Jean` (the prelude, from `jeanc --prelude`) and each paper it cites. `\JeanCite{part1}` makes jeanc read `part1.tex` for its notation and labels, which become `part1:lem:x`. The driver builds the cited paper with `jeanc --library` (no answer) and checks it first, in `build/<paper>/`. In LaTeX, `\JeanCite` uses `xr-hyper` to read `build/tex/part1.aux`, so `./jean --pdf part2.tex` typesets part1 first. Restating a cited paper's `\JeanRelation`/`\JeanFunction` is allowed, and is needed for LaTeX.
- **Barcodes are `Array Char`**: `s_i` is `Jean.nth` and `⟨…⟩` is `Jean.tabulate`, each with grind lemmas in the prelude. `List.getD` was O(i), which was too slow for part 2's single 24,000-character barcode.

- **Toolchain.** `lean-toolchain` pins Lean 4.36.0 through elan. That toolchain's `bin/` also ships `leanchecker`, `leanchecker-paranoid`, `leanexport` and `nanoda_bin`, which `./jean --pedantic` runs. `lean4lean` in 4.36.0 can't read its own `.olean`s ("incompatible header"), so it isn't used. There is no Mathlib; the prelude (`src/prelude.lean`, embedded via `xxd -i`) is plain core Lean.
- **Proofs are mostly `grind`.** `\Follows{labels}` becomes `grind [names]`, where each label maps to the Lean names it defines. When `grind` fails, split the argument into smaller lemmas in the paper rather than reaching for `\Lean{...}`. `grind` can't instantiate `∀ q, ... → ¬ P q` with a λ `P`, which is why `\Minimality{i}` exists. It also often won't instantiate a hypothesis's `∀` at a computed term (`j = i - p`): write `\Apply{lem:x}{j = i - p}`, which becomes `have := x (j := i - p)` (Lean named arguments; the lemma's hypotheses stay as premises).
- **Lean 4.36 deprecates many lemma names** (`if_pos`, `if_true` ...), and warnings are errors, so prefer `split` and `simp only [..., ↓reduceIte]` in the prelude.
- **Prototype first.** For new maths, write the target Lean by hand in the scratchpad and check it with `lean -DwarningAsError=true`, then write the paper.
- **Verify a change** with `./jean part1.tex < test.in` (16) and `./jean part2.tex < test2.in` (16), both with `--pedantic`, check that `node jeanc.mjs` output is byte-identical to `./build/jeanc`, and render `./jean --pdf part1.tex` to look at it. BasicTeX lacks `cleveref` and `enumitem`. Write references as `\JRef{lem:x}`, not `\autoref`, which names the shared theorem counter wrongly.
- **`part1.pdf` and `part2.pdf` are committed.** They don't contain the input.

### Jacket (day 5) specifics

Jacket is a Lisp interpreter: `./build/jacket part1.jkt < input`, or `node run.mjs part1.jkt` for wasm. The host interface is the day 1–2 one: `plat_write`, `plat_input` and `plat_fail`, with `jacket_run(name, src, len)`.

- **The evaluator is a loop over an explicit frame stack** (`K_IF`, `K_SEQ`, `K_ARGS`, `K_MACRO` ...), with tail calls. `run()` is re-entered only by reader macros, which the C reader calls.
- **There is a garbage collector**, unlike days 1–4: a Lisp's loops allocate on every call. Value cells are mark-swept at one safe point, the top of `run`'s `eval:` loop, and only when `run_depth == 1` and the reader isn't mid-list (`reading == 0`). Anything a new feature keeps in a C global must be added to `gc()`'s roots. Build with `-DGC_MIN=50` to collect constantly, and check that the output is unchanged.
- **Primitives** are listed once in the `PRIMS(X)` X-macro, with their arity; add a `case` in `prim()`. `eval`, `apply` and `macroexpand-1` are handled in `run()` itself, because they re-enter the evaluator.
- **Most of the language is `src/prelude.jkt`**, embedded with `xxd -i`. A macro call is expanded once and the expansion overwrites the call site.
- **No 64-bit `__builtin_mul_overflow`, and no `(a * b) / b != a` check**: in wasm32 both need compiler-rt's `__multi3`, which the freestanding build doesn't link. Use `mul_ovf`.
- **The user's shell aliases `cc`** to something else, so when compiling by hand outside `make`, call `/usr/bin/cc`.

### Jalltalk (day 6) specifics

Jalltalk is a bytecode VM: `./build/jalltalk part1.jal < input`, or `node run.mjs part1.jal` for wasm. The host interface is the day 1–2 one (`plat_write`, `plat_input`, `plat_fail`) plus `plat_read` (for `import`, given a path already resolved against the importing file), with `jalltalk_run(name, src, len)`. The interpreter reads stdin at startup, so always redirect it (`< /dev/null`) when running test programs, or it hangs.

- **The only globals are classes.** The top level allows only `class`, `extend` and `infix`/`infixr`, and the runtime makes `Main input` and sends `#main`. This was the user's call: don't add top-level `val`/`fun` back. Helpers are methods (`#displayNl x`, `#error: self "..."`, `#not b`); `ref` is syntax for the class `Ref`.
- **Each class is compiled when it's declared** (one AST per declaration, then `cexp` to bytecode). So constructor patterns (`Light id`) resolve the class at parse time.
- **The VM never recurses in C.** `run()`'s loop has three shared paths: `send`, `call` (applying blocks, selectors, classes and partials to n arguments) and `deliver`. Over-application moves the extra arguments below the head, counted in `extra` and in `Frame.extra`, and applies them to the result. `TSEND`/`TCALL` reuse the frame only when `extra == 0`; the compiler always emits `RETURN` after them, which handles the fallback.
- **`if`, `andalso`, `orelse` and `while` are inlined** (`JUMPF`/`JUMPT`). A non-Boolean condition is sent `#mustBeBoolean` and the jump re-runs on the answer.
- **Patterns are message sends** (`#isEmpty`, `#head`, `#tail`, `#at:`, `#=`); constructor patterns use `OP_ISKIND` plus `OP_FIELD`.
- **Primitives** are listed in the `PRIMS(X)` X-macro as (id, class, selector). Control primitives (`value:`, `perform:withArguments:`) are handled in `run()`. Most of the library is `src/prelude.jal`.
- **`part2.jal` imports `part1.jal`** (`import` loads another file's classes; a redeclared class replaces the old one, so part 2's `Main` wins). Keep part 1's `Light`/`Airfield` general enough for part 2 to extend or subclass.
- **Identity hashes are addresses**, so `Set`/`Dictionary` iteration order differs between native and wasm (part 2 may start from a different corner). Answers must not depend on it.
- **Verifying part 2:** the example needs different coordinates, so `sed` the `val manual = ...` line of `part2.jal` (example: 1 at 11 20, 2 at 10 22, 3 at 12 20, `wanted = 7`, which should give `12,22`) into the scratchpad, with a copy of `part1.jal` beside it for the import. Check random grids against a Python reference with random rotations, flips and scales.
- **No GC**: a 512 MB bump arena. A 301×301 grid uses about 280 MB natively.

