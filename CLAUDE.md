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

