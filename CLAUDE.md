# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this repo is

Advent of Code 2026 solutions, where **each day is its own small programming language**. A day directory (`NN-puzzle-name/`, e.g. `01-dusty-shed/`) contains:

- an interpreter or compiler written in C
- a `README.md` documenting the language's features
- the solutions, written in that language: `part1.<ext>` and `part2.<ext>`
- `test.in`, the example input from the puzzle text

The user's priorities are **fast compile times** and **portability (wasm output)**. A new day should keep both.

Add each new day to the table in the root `README.md`. Real puzzle inputs (`input.txt`, `puzzle-input.in`) are gitignored, because Advent of Code asks that inputs not be shared. Never commit one.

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

### miniJanren (day 7) specifics

miniJanren is an interpreter: `./build/janren part1.jan < input`, or `node run.mjs part1.jan` for wasm. The host interface is the day 1–2 one: `plat_write`, `plat_input` and `plat_fail`, with `janren_run(name, src, len)`. It reads stdin at startup, so redirect it (`< /dev/null`) when running test programs.

- **Two arenas.** `perm` holds the program, imperative values, answers and tables. `heap` holds the search, and it's reset to a choice point's mark on backtracking (as in the WAM), which is why there's no GC. Anything that must outlive a branch has to be copied to `perm` with `reify` (with `searching = 0` so `talloc` goes to `perm`).
- **Choice points are only made between goals.** A string pattern with several matches becomes a `glob` frame on the continuation, and its pieces are pushed as constraint frames. Don't push a choice point in the middle of `post` or `unify`: on backtracking, the rest of that goal would be lost.
- **`post` decides an equation**: plain unification, a string pattern (`glob_match`, every split), `expr(`/`toString(` inverses, or linear arithmetic over exact fractions (`lin`). If none applies, it suspends the equation into `store`, watching each of its unknowns (`Var.watch`). `bind` wakes a variable's watchers by pushing them onto the continuation and marking them `done`. Waking the whole store on every binding was quadratic and ran out of memory.
- **Linear equations are CLP(Q)**: `post` sums one up in an `Acc`. With one unknown it binds it; with more it suspends. When the continuation is empty, `eliminate` takes the waiting equation with the fewest unknowns and binds its last unknown to a `K_LIN` expression in the others (Gaussian elimination by substitution). Don't eliminate eagerly: on part 1's trees that builds 1/2^depth coefficients and overflows. `walk` brings a stale `K_LIN` up to date (`norm_var`, with an explicit stack) and returns a number once it has no unknowns. The trail stores (slot, old value) pairs, because that update rebinds a variable and watch lists change too. Everything that inspects terms has to treat `K_LIN` like `K_OP`.
- **`expr("NAME")` in a search is a Run-wide logic variable** (`dyn`, a list saved in each choice point). Both parts `prgmEQN` (shared `EQN.jan`) and use it, a goal-level `For(` and `L(I)` indexing to post every line as an equation, then read `expr("SHOVEL")` or `expr("X")`.
- **`Table NAME`** keys by the call's arguments printed with `_` for unknowns, and keeps only the first answer. Without it, part 1 is exponential when locations are reused.
- **`prgmNAME` runs `NAME.jan`** from the directory of the file that uses it, through `plat_read`. It's inlined when the program is parsed, so its `Rel`s exist everywhere. Both parts share `EQN.jan`. Nodes record their file (`Node.file`, `Cons.file`) for error messages.
- **Verify** part 1 on random inputs against a Python reference: trees, DAGs (reuse), a 3000-deep chain, and the "diamond ladder" (exact fractions with large denominators). Verify part 2 on random consistent systems (places only referenced, places defined twice) against the generator's true positions, and check that every `_,_` answer is really undetermined with a rank test.

### Jratch (day 8) specifics

Jratch is a block language with a browser editor: `./build/jratch part1.jr < input`, or `node run.mjs part1.jr` for wasm. `make ide` builds `build/jratch.html`, one file with the wasm inlined as base64 (`ide/build.mjs`), so it opens from `file://`. The host interface is the day 1–2 one (`plat_write`, `plat_input`, `plat_fail`), with `jratch_run`, plus `jratch_json` (a program's blocks as JSON) and `jratch_specs` (the block list), exported to wasm as `jratch_parse` and `jratch_blocks`.

- **The file format is the editor's save format**: each script starts with `@ x y` (its place on the canvas), then one block per line. A `<` or `>` groups a boolean when it touches its contents and compares when spaced, so the printer must always space operators.
- **One grammar**: blocks are listed once in the `SPECS(X)` X-macro (id, JSON name, shape, category, spec text with `%n %s %b %v %l` slots). The C parser matches lines against them, and the editor gets them from `jratch_blocks`. Adding a block means an entry there, a `case` in `eval_block` or `exec`, and optionally palette defaults in `ide/editor.js` (`DEFAULTS`).
- **The editor parses with the wasm and prints with `ide/core.js`.** After changing either side, run `node roundtrip.mjs part1.jr` (and on a program that uses every block): text → JSON → text must be identical. Literals typed as strings carry `"quoted": true` so `"10"` round-trips.
- **Stepping**: `jratch_start` parses, then `jratch_step(n)` runs n statements (comments don't count) and returns the next one's `sid`, or -1 when done; `jratch_run` is a loop of those. A `sid` is the statement's index in file order (pre-order: a C block before its body, `body` before `else`), assigned in `parse` and matched by `counting` in the editor's `render()`, so keep the two traversals in step. `jratch_state` gives variables, lists and the running block's inputs as JSON; `jratch_current` names the block that failed. Wasm exports them as `jratch_begin`, `jratch_next`, `jratch_vars` and `jratch_now`. Any change to the program ends a step session.
- **The wasm instance is reused** (for parsing in the page, and in the run worker), so `reset()` clears all global state at the start of `jratch_run` and `jratch_json`. Anything new kept in a global must be reset there.
- **Scratch semantics**: global variables and lists, custom blocks without return values (they set a variable), text that looks like a number is one, case-insensitive comparison. Statements run on an explicit frame stack (`F_SEQ`, `F_REPEAT`, `F_CALL` ...); expressions recurse in C, which is fine because they can't call custom blocks.
- **Test the editor in Chrome** by serving `build/` on 127.0.0.1 (`python3 -m http.server`) and dragging with the browser tools. "Make a block" uses `prompt()`, which blocks the browser tools, so create defines through the code panel instead. Clear `localStorage` before reloading, or the autosaved program comes back.
- **Verify** part 1 against a Python brute force (build the string) for small starts, and against the trace-back method for starts up to 10^15; native and wasm must agree.

### Jot (day 9) specifics

Jot is an APL-family interpreter: `./build/jot part1.jot < input`, or `node run.mjs part1.jot` for wasm. The host interface is the day 1–2 one (`plat_write`, `plat_input`, `plat_fail`), with `jot_run`, plus `jot_terse` (exported to wasm as `jot_short`).

- **Two spellings, one language.** The `aliases[]` table maps English names to glyph text (`fixpoint` is `⍣≡`, `sum` is `+/`, `is` is `←`), and the lexer lexes that text in place of the name. The user's call: solutions are written in English and end with a `⍝ Terse:` block, which is `jot --terse` output (glyphs, one-letter names, no comments) with `⍝ ` in front. After editing a solution, regenerate it and run `./check.sh partN.jot`, which checks that the block is current and that it prints the same answer.
- **Evaluation works straight from the tokens** (`expr`): items are built left to right, monadic operators take the item before them, dyadic ones also take one operand token or group after (`operand`), and then the functions are applied right to left. A list ending in a function is a train. `/ ⌿ \ ⍀` are operators after a function, and functions otherwise.
- **Arrays are flat** (numbers or characters, any rank up to 8, as doubles), with index origin 0. Ops that move data go through `remap` (a source index for each element on each result axis).
- **Memory is reference counted**, with power-of-two free lists over a 1 GB static heap. Functions take borrowed `Arr *` and return a new reference. `zalloc` doesn't zero memory: use `zcalloc` when that matters (stale column widths in `format` were a bug).
- **Dfns can't recurse**: each call is a C call (`call_dfn` → `expr`), so a `{` token that's already running is an error. Loops are `⍣`, `/` and `¨`.
- **Verify** part 1 against `ref.py`-style local propagation (arc consistency to a fixpoint), not anything stronger: "try each shape and look for a contradiction" overshoots the third example (2080566 instead of 1853455). Generate valid random boards as covers by loops (plaquette flips from 2×2 loops) with 2×2 obstruction blocks, then damage cells. Don't crop them, which makes them inconsistent.

### JOOP (day 10) specifics

JOOP is a bytecode VM: `./build/joop part1.joop < input`, or `node run.mjs part1.joop` for wasm. The host interface is the day 1–2 one plus `plat_read` (for `require_relative`), with `joop_main(name, src, len, mode)`. Stdin is read only when a program asks for it. `--diagram` (text) and `--diagram=svg` draw the class diagram instead of running.

- **The user's call:** the solution optimizes for OOP architecture (inheritance, abstract classes, public and private methods, static methods), not for succinctness. `part2.joop` does `require_relative "part1"` and swaps in another `Dispatcher`; part 1's main program is behind `if __FILE__ == $0`.
- **Phases**: `parse_file` (everything, classes in any order) → `link_class` (layouts, method tables `vt`, the OOP checks) → `finish_fn` (bytecode, plus checks on self calls and calls on named classes) → `run`. Locals are resolved while parsing, which is also when a variable is marked `captured` (it then lives in a `Cell`).
- **Primitives** are listed in the `PRIMS(X)` X-macro as (id, class, name), need a `primitive def` in `src/prelude.joop` for their signature, and a `case` in `prim()`. `new`, `call`, `raise` and `send` are handled in `run()`. A primitive raises by returning `raise_(...)` (which is `UNDEF`).
- **C can't call back into JOOP**, so hash keys and arrays whose elements define their own `==`/`hash` take a slow path in the prelude (`Hash#entry_for`, `Array#==`): the native primitive answers nil to ask for it.
- **The GC runs only at `OP_LOOP` and on entering a method or block.** Anything new kept in a C global must be marked in `gc()`. Build with `-DGC_MIN=50` (and `-fsanitize=address,undefined`) to collect constantly, and check that the output is unchanged.
- **`src/diagram.c` is included by `joop.c`.** It lays out in character cells and draws them as text or SVG. After changing it, `part1.joop` or `part2.joop`, regenerate `part1.svg` and `part2.svg` (`./build/joop --diagram=svg part1.joop > part1.svg`) and look at them (`rsvg-convert part1.svg -o x.png`).
- **Verify** part 1 against a BFS over the joint set of robot positions, on small random maps (blocked and unreachable ones too).
- **Verify** part 2 (example: 11424) against a joint BFS too, where a robot is held up by another only if that one can't move. Regions that can never be settled are common in random ones, and an impossible region makes A* visit every state: four 11×11 mazes took 43 s. A* keeps one bit per finished state and gets the step count back as priority − estimate; storing the counts in a `Hash` ran out of memory.

### Jawk (day 11) specifics

Jawk is a bytecode interpreter: `./build/jawk part1.jawk < input`, or `node run.mjs part1.jawk` for wasm. Both take `-F`, `-v name=value`, `-e 'program'` and input files. The host interface is the day 1–2 one (`plat_write`, `plat_input`, `plat_fail`), with `jawk_run(name, src, len, sets, setslen)`. Input is read only if the program has a line rule or an `END:`.

- **The user's call:** awk's mechanics in Factor's syntax, with words and match rules both stack-based. The user started part 1 in awk first, to see what part 2 would need. That program is kept in the README, and `part1.awk` and `part2.awk` aren't committed.
- **Phases**: `scan` (declares every word and variable, so order doesn't matter) → `compile_all` → `check_def` → `run_lines`. `scan` and `compile_all` each tokenize the whole source, so a new top-level form goes in `forms[]` and has to be skipped by one and compiled by the other.
- **The stack checker runs the bytecode on an imaginary stack** (`check_code`), and runs a literal quotation where it's used, on the stack it would see. A combinator's behaviour comes only from its declared effect (`..a` and `..b` are the rest of the stack), so a new one needs no checker code. Quotations from variables, arrays or `compose` are unknown to it, and need `call( a -- b )`, which is checked at run time. So primitives still have to guard against an empty stack (`pop`, `need`).
- **Primitives** are listed in the `PRIMS(X)` X-macro, need a `PRIM:` line in `src/prelude.jawk` for their effect, and a `case` in `prim()`. The ones before `LASTCONTROL` are handled in `run()`, as frames: loops call their quotation again from `resume:`.
- **The GC runs only on entering a word or quotation** (`SAFEPOINT`). Anything new kept in a C global must be marked in `gc()`. Build with `-DGC_STRESS -fsanitize=address,undefined` to collect every time, and check that the output is unchanged.
- **Verify** part 1 (example: 3545, starting from 2026) by running random programs forwards, and part 2 (example: 40) by trying every start on small random programs. On a real input, both ends of each range from `-v list=1` should give 2026, and the numbers just outside shouldn't.

### Luaj (day 12) specifics

Luaj is a compiler to the BEAM: `./luaj part1.luaj < input` compiles with `build/luajc` (C, writes Core Erlang), then runs `erlc` and `erl`. It needs Erlang/OTP from Homebrew. `LUAJC="node run.mjs" ./luaj part1.luaj` compiles with the wasm build instead; its Core Erlang must be byte-identical to the native build's. The host interface is `plat_out`, `plat_err` and `plat_fail`, with `luaj_compile(name, src, len)`.

- **The user's call:** Lua's syntax running on the BEAM, through Core Erlang rather than BEAM assembly. Its semantics are Erlang's: values never change, so `t.x = 1` rebinds the local `t`. `t.x` is the atom key `:x`, and `x:f()` is a method call when `x` is a local, and a call to the Erlang module `x` otherwise.
- **Code generation is continuation-passing**, straight from the tree (`gen_stmts`). `Env` maps each Lua local (by `id`) to the Core variable holding it now. Every if, loop, `receive` and `match` gets a join function taking the outer locals that `assigned_stmt` finds it may change. Loops are `letrec` functions. Nothing follows a statement in Core, so a block ends with `finish(k)`.
- **The runtime is Erlang** (`src/luaj.erl`, module `luaj`). Operators and built-ins compile to calls into it, and `src/builtins.h` lists the ones programs can call, with their arities. Adding one means an entry there and an exported function there.
- **Line numbers** come from `-| [Line, {'file', "x.luaj"}]` on every call. Without the file, Erlang's stack traces drop the line.
- **Part 1 relies on a property of the schematic:** at every level, an expanded room connects to the outside only through the middle door of each side, so it's a room with four doors and a 4×4 table. `expand` checks this and stops if it fails. The real input has 19×19 rooms and about 10^22 junctions, so don't go back to following pipes.
- **Verify** part 1 (the example: 40, 222, 1168 and 6006 after 0 to 3 expansions, and 19472200 after 8) against a brute-force BFS of the built map. Use random schematics, with expansions 0 to 2, whose templates have a sealed room (one whose template is all itself) on every edge cell but the middles. Make the rooms fairly open, or most have no path. Plain random schematics should all be refused, never answered wrongly.
