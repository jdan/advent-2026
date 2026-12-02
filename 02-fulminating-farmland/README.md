# NINELIVES

A concatenative language, like Forth or Joy, whose stack is exactly **nine
slots deep**, one for each of the cat's lives. Written for
[Day 2: Fulminating Farmland](https://adventofcode.com/2026/day/2).

```
: dist  swap - 1 - 6 mod 1 + ;
: step
  "roygbv" find
  dup 0 < [ drop ] [ over over dist rot drop rot + swap ] if ;

0 0
[ getc dup 0 < [ drop 0 ] [ step 1 ] if ] loop
drop .
```

## Part 2

Part 2 rearranges the program so that every move is as long as possible.
`part2.nl` doesn't simulate that. The robot always uses up its current
colour first (distance 6), then steps back to the nearest colour it still
has, so it sweeps backwards from red exactly once. That makes the answer

    6 × (number of instructions) − (largest steps-back from red of any colour used)

which needs only two of the nine slots. The comments in `part2.nl` walk
through why.

## Building and running

```sh
make                 # native: build/nl
make wasm            # build/nl.wasm (freestanding, no WASI)

./build/nl part1.nl < test.in        # puzzle's example → 16
./build/nl part2.nl < test2.in       # part 2's example → 32
pbpaste | ./build/nl part1.nl        # input copied to the clipboard
pbpaste | node run.mjs part1.nl      # same, via the wasm build
```

The project is built the same way as [day 1](../01-dusty-shed/): a
freestanding C core (`src/nl.c`) with no libc, a native host (`src/main.c`),
and a wasm host (`src/wasm.c`, exporting `nl_buffer` and `nl_main`).

## The nine lives

The stack is nine registers, ① (top) through ⑨ (bottom). They always exist,
and they all start as `0`.

- **Pushing** shifts every value down one slot. Whatever was in ⑨ falls off
  and is gone: the cat has lost a life. There is no overflow error.
- **Popping** shifts every value up and refills ⑨ with `0`. There is no
  underflow error either.

```
1 2 3 4 5 6 7 8 9 .s     →  9 8 7 6 5 4 3 2 1
10 .s                    →  10 9 8 7 6 5 4 3 2      (the 1 is gone)
drop drop .s             →  8 7 6 5 4 3 2 0 0
```

`.s` prints all nine slots, top first. It's the main debugging tool.

## Syntax

| Syntax | Meaning |
| --- | --- |
| `42` `-7` | push a number |
| `'r` | push a character's byte value (`'r` is 114) |
| `"roygbv"` | push a string (used with `find` and `.`) |
| `[ … ]` | push a quotation: code as a value, run later |
| `: name … ;` | define a word (top level only; words may recurse and refer to later definitions) |
| `# …` | comment to the end of the line |

Values are 64-bit integers, strings or quotations. Arithmetic on a string or
quotation is an error.

## Words

Stack effects are written `( before -- after )`, with the top on the right.

| Word | Effect | |
| --- | --- | --- |
| `dup` | `( a -- a a )` | |
| `drop` | `( a -- )` | |
| `swap` | `( a b -- b a )` | |
| `over` | `( a b -- a b a )` | |
| `rot` | `( a b c -- b c a )` | |
| `nip` | `( a b -- b )` | |
| `+ - * /` | `( a b -- c )` | `/` rounds down (floor) |
| `mod` | `( a b -- c )` | result has the sign of `b`, so `-7 6 mod` is `5` |
| `= < >` | `( a b -- flag )` | 1 or 0 |
| `not` | `( a -- flag )` | |
| `call` | `( [q] -- … )` | run a quotation |
| `if` | `( flag [then] [else] -- … )` | |
| `loop` | `( [body] -- … )` | run body, pop a flag, repeat while it's nonzero |
| `times` | `( n [body] -- … )` | run body n times |
| `getc` | `( -- c )` | next byte of stdin, or `-1` at the end |
| `find` | `( c "str" -- i )` | index of byte `c` in the string, or `-1` |
| `.` | `( a -- )` | print a number or string and a newline |
| `emit` | `( c -- )` | print one byte |
| `.s` | `( -- )` | print all nine lives |

## Errors

Errors hiss: `hiss! (line N): expected a number`. The program exits with
status 1.

The interpreter uses its own return stack instead of recursing in C, so deep
recursion behaves the same natively and in wasm. It allows up to 100,000
nested calls.
