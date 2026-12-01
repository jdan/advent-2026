# アレイラング (ARRAYLANG)

A small array language in the APL/J/K family, written for
[Day 1: Dusty Shed](https://adventofcode.com/2026/day/1).

```
いど ハ ヨ              ※ every ID from stdin
ゆ ハ ユ いど            ※ the distinct IDs
かず ハ ゆ カ いど        ※ how often each distinct ID appears

*ー 3 ト ゆ イ ダ かず    ※ grade by count (desc), pick IDs, take 3, product
```

## Building and running

```sh
make                 # native: build/arl
make wasm            # build/arl.wasm (~12 KB, freestanding, no WASI)

./build/arl part1.arl < test.in       # puzzle's example → 186276
./build/arl part2.arl < test.in       # puzzle's example → 193050
pbpaste | ./build/arl part1.arl       # input copied to the clipboard
pbpaste | node run.mjs part1.arl      # same, via the wasm build
```

The interpreter core (`src/arl.c`) uses no libc at all. It allocates from a
static bump arena and writes its own number formatting. Each host supplies
three functions: `plat_write`, `plat_input` and `plat_fail`.
`src/main.c` is the native host. `src/wasm.c` exports `arl_buffer` and `arl_main`
and imports `env.host_write` and `env.host_fail`, so it works in a browser
or in Node (`run.mjs`) with no WASI shim. The wasm build needs `clang` with the
wasm32 target and `wasm-ld` (`brew install llvm lld`).

## The language

**Values.** Every value is a flat vector of 64-bit integers. A scalar is a
one-element vector. There are no nested arrays, floats or strings.

**Evaluation is right to left, with no precedence**, as in APL and K:
`1 + 2 × 3` is `7`, and `(1 + 2) × 3` is `9`. A verb with a value on its left
is dyadic. A verb with nothing on its left is monadic.

**Scripts.** Katakana are primitives, hiragana are variable names, and digits
are numbers. Katakana and hiragana never mix, so the lexer never has to guess.

| Syntax | Meaning |
| --- | --- |
| `1 2 3` | vector literal (numbers next to each other form a strand) |
| `¯5` | negative literal (APL's high minus) |
| `なまえ ハ expr` | assignment, read as "*name* wa …" (silent) |
| `ヨ` | **ヨ**む (yomu, "read"): every integer in stdin, as a vector |
| `※ …` | comment (※ is the Japanese reference mark) |
| any other line | is evaluated and printed |

Fullwidth input from a Japanese IME works: `１２ ＋ ３`, `（ ）`, and `×` `÷`
are aliases for `*` `%`.

### Verbs

| Verb | Monadic `f y` | Dyadic `x f y` |
| --- | --- | --- |
| `+` | | add |
| `-` | negate | subtract |
| `*` `×` | | multiply |
| `%` `÷` | | floor divide |
| `=` `<` `>` | | compare (1/0) |
| `マ` **マ**ックス | | max |
| `ミ` **ミ**ニマム | | min |
| `ナ` **ナ**ラベル (narabe, "line up") | `0 1 … y-1` | |
| `リ` **リ**バース | reverse | |
| `カ` **カ**ウント | length | how many times each `x` occurs in `y` |
| `ユ` **ユ**ニーク | distinct values, in first-seen order | |
| `ア` **ア**ップ | grade up (indices that sort ascending) | |
| `ダ` **ダ**ウン | grade down | |
| `ソ` **ソ**ート | sort ascending | |
| `ト` **ト**ル (toru, "take") | first element | take `x` (negative: from the end) |
| `ド` **ド**ロップ | | drop `x` (negative: from the end) |
| `イ` **イ**ンデックス | | `x[y]` (negative: from the end) |

Arithmetic, comparison, `マ` and `ミ` are **pervasive**: they work element-wise
and extend a scalar to fit, so `ナ 5 * 2` → `0 2 4 6 8`. Grades are stable.
`ユ` and dyadic `カ` use a hash table, so both run in linear time.

### Adverbs

An adverb follows a pervasive verb and applies it across a vector:

| Adverb | | Example |
| --- | --- | --- |
| `ー` (chōonpu, the long-vowel bar) | reduce, folding left | `+ー ナ 5` → `10` |
| `ヽ` (katakana iteration mark) | scan | `+ヽ ナ 5` → `0 1 3 6 10` |

`+ー` of an empty vector is `0` and `*ー` is `1`.

### Errors

Errors print `エラー (line N): …` and exit with status 1.

## How the solution works

Part 1 (`part1.arl`) ends with `*ー 3 ト ゆ イ ダ かず`. Reading it from right
to left:

1. `ダ かず`: the indices of the counts, highest count first
2. `ゆ イ …`: the distinct IDs, most common first
3. `3 ト …`: the top three
4. `*ー …`: their product

Part 2 (`part2.arl`) asks for the three *least* common IDs. It's the same
program with `ダ` (grade down) swapped for `ア` (grade up).
