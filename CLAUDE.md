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
