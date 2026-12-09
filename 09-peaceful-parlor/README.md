# Jot

An array language in the APL family that you can write two ways: in APL's
glyphs, as briefly as possible, or in English. Made for
[Day 9: Peaceful Parlor](https://adventofcode.com/2026/day/9). (∘ is called
"jot" in APL, and a jot is a very small amount of writing.)

Here are Fibonacci numbers and primes in English:

```
⍝ The nth Fibonacci number: step the pair 0 1 forward n times, then take its first.
fib is {first (next power omega) 0 1}
next is {omega[1], sum omega}
fib each range 10                ⍝ 0 1 1 2 3 5 8 13 21 34

⍝ The primes below n: the numbers with exactly two divisors.
primes is {(2 equal plus reduce_first 0 equal outer residue selfie range omega) replicate range omega}
primes 30                        ⍝ 2 3 5 7 11 13 17 19 23 29
```

And here is the same program as `jot --terse` writes it:

```
a←{⊃(b⍣⍵)0 1}
b←{⍵[1],+/⍵}
a¨⍳10
c←{(2=+⌿0=∘.|⍨⍳⍵)/⍳⍵}
c 30
```

Some things to notice:

- **Functions** are `{ }`, with `omega` (`⍵`) as the right argument.
- **Operators** take functions and make new ones. `next power omega` is
  `next` applied ⍵ times, `fib each` applies `fib` to every number, and
  `plus reduce_first` sums down the columns.
- **Whole arrays at once.** `range omega` is `0 1 … n-1`, and
  `outer residue selfie` divides every one of those by every other, making
  an n × n table of remainders. `0 equal` marks the ones that divide
  evenly, the sum counts the divisors in each column, and `replicate` keeps
  the numbers with exactly two.
- **Right to left, no precedence**, so there are few parentheses, and
  numbers side by side (`0 1`) are a vector.

Every glyph has English names, and the lexer turns each name back into its
glyph, so the two spellings mix freely. `jot --terse` goes the other way:
glyphs, one-letter names, no comments, no spaces it doesn't need. The
solutions are written in English, and each ends with its terse self in a
comment.

## The puzzle

A board of traces, some damaged (`.`). Each trace connects two of its four
sides, as `| - F 7 L J` do, and never through an obstruction (`#`) or off
the board. Deduce what you can about the damaged ones, then add up a cost
for each trace you know.

[part1.jot](part1.jot) keeps, for every cell, the set of shapes it could
be: a row of six 0s and 1s, so the board becomes a rows × columns × 6
array. Each step looks at all four neighbors of every cell at once
(`neighbor_up` and the rest). A cell keeps a shape only if each neighbor
could agree with it, by connecting back or by not connecting. `fixpoint`
repeats the step until nothing changes. On realistic boards that takes
10 to 20 steps, and a 140 × 140 board takes about 0.3 seconds.

Part 2 repairs every damaged trace so that all of them make one closed
loop. [part2.jot](part2.jot) adds one rule to part 1's deduction: two
cells on the same stretch of connected traces can't be joined, because that
closes a loop that leaves the rest of the board out. The two take turns
until nothing changes, and that solves the board without any guessing.

Telling which cells share a stretch is the hard part in array form.
Spreading a number along a stretch one cell per step would take thousands
of steps, so the program uses pointer doubling. A walker leaves each cell in
each of its two directions, and every round it jumps twice as far,
remembering the smallest cell number it has passed. After 16 rounds, every
cell knows the smallest number on its stretch.

## Running it

```sh
make                              # build/jot
make wasm                         # build/jot.wasm (no WASI)

./build/jot part1.jot < test.in   # → 290521
./build/jot part2.jot < test.in   # → 662985
pbpaste | ./build/jot part1.jot   # the puzzle input, from the clipboard
pbpaste | node run.mjs part1.jot  # the same, with the wasm build
./build/jot --terse part1.jot     # in glyphs
./check.sh part1.jot              # is the terse comment up to date, and does it agree?
./check.sh part2.jot
```

## The language

APL's rules:

- **Right to left, no precedence.** `2 × 3 + 4` is 14.
- **Glyphs are functions.** A function takes an argument on its right, and
  maybe one on its left: `⍴ x` is x's shape, `2 3 ⍴ x` reshapes it.
- **Operators make functions.** `+/` sums, `∘.×` is a times table and
  `+.×` is matrix multiplication.
- **Arrays.** Single values side by side are a vector (`1 2 x 3`, if x is a
  single number), and `'text'` is a vector of characters.

Jot's own choices:

- **Flat arrays.** An array holds numbers or characters, in any number of
  axes, but no arrays inside arrays.
- **Index origin 0.** `⍳ 3` is `0 1 2`.
- **Printing.** At the top level, a line that isn't an assignment prints
  its value. `⎕←x` (or `show x`) prints from anywhere.
- **Negative numbers** are written `¯3`, as in APL. `-3` is minus 3.
- **Comments** start with `⍝`, and statements are separated by new lines or `⋄`.
- **Input.** `⍞` (`input`) is the puzzle input, as a matrix of characters,
  one row per line.

### Names

| Glyph | English | | Glyph | English |
| --- | --- | --- | --- | --- |
| `←` | `is` | | `⍺` `⍵` | `alpha` `omega` |
| `+` | `plus`, `conjugate` | | `⍴` | `shape`, `reshape` |
| `-` | `minus`, `negate` | | `,` | `ravel`, `join` |
| `×` | `times`, `sign` | | `⍪` | `table`, `stack` |
| `÷` | `divide`, `reciprocal` | | `⍳` | `range`, `index_of` |
| `\|` | `abs`, `residue` | | `⍸` | `where` |
| `⌊` `⌈` | `floor`, `min`; `ceiling`, `max` | | `↑` `↓` | `take`; `drop` |
| `*` `⍟` | `exp`, `pow`; `ln`, `log` | | `⌽` `⊖` | `reverse`, `rotate`; `reverse_first`, `rotate_first` |
| `!` | `factorial`, `choose` | | `⍉` | `transpose` |
| `○` | `pi_times` | | `∊` | `member`, `enlist` |
| `~` | `not`, `without` | | `⍋` `⍒` | `grade_up`; `grade_down` |
| `∧` `∨` | `and`; `or` | | `≡` `≢` | `match`, `depth`; `tally`, `mismatch` |
| `⍲` `⍱` | `nand`; `nor` | | `⊃` | `first`, `pick` |
| `<` `≤` `=` | `less`, `less_eq`, `equal` | | `⊣` `⊢` | `left`; `right` |
| `≥` `>` `≠` | `greater_eq`, `greater`, `not_equal` | | `⌷` | `at` |
| `⍐` `⍗` | `neighbor_up`; `neighbor_down` | | `⊥` `⊤` | `decode`; `encode` |
| `⍇` `⍈` | `neighbor_left`; `neighbor_right` | | `⌹` | `matrix_inverse`, `matrix_divide` |
| `⍕` | `format` | | `∪` `∩` | `unique`, `union`; `intersect` |
| `⍞` | `input` | | `⍬` | `empty` |

| Operator | English | Meaning |
| --- | --- | --- |
| `f/` `f⌿` | `reduce`, `reduce_first` | fold along the last (first) axis, from the right |
| `f\` `f⍀` | `scan`, `scan_first` | every prefix, folded |
| `n/` `n⌿` `b\` | `replicate`, `compress`, `replicate_first`, `expand` | with an array on the left, `/` copies each item n times |
| `f¨` | `each` | f on each element |
| `f⍨` | `swap`, `selfie` | `a f⍨ b` is `b f a`, and `f⍨ b` is `b f b` |
| `∘.f` | `outer` | every pairing: `a outer times b` |
| `f.g` | `dot` | inner product: `a plus dot times b` |
| `f⍣n` `f⍣g` | `power` | f n times, or until `new g old` |
| `f⍣≡` | `fixpoint` | f until nothing changes |
| `f∘g` `A∘f` `f∘A` | `compose` | `f g ⍵`, or bind an argument |

Some names stand for more than one glyph: `sum` is `+/`, `product` is
`×/`, `any` is `∨/`, `all` is `∧/`, `maximum` is `⌈/` and `minimum` is
`⌊/`.

The neighbor glyphs are Jot's own. In `⍐ x`, each cell gets the value of
the cell above it in x, so the rows move down one, and 0 (or a space) fills
in past the edge. `f ⍐ x` fills with f instead. They work on the first two
axes, so a grid of anything works.

### Functions

- **Defining.** `{ }` makes a function: `⍵` is its right argument and `⍺`
  its left. Assignments inside are local, and the first expression that
  isn't an assignment is the result.
- **Guards.** `cond : result` returns early when cond is 1.
- **A default for ⍺.** `⍺ ← x` sets ⍺ only if the function was called
  without a left argument.
- **Trains.** `(f g h) ⍵` is `(f ⍵) g (h ⍵)`, and `(g h) ⍵` is `g (h ⍵)`:
  `(+/ ÷ ≢)` is the average.
- **Indexing.** `x[i;j]` indexes an array, and an empty index means the
  whole axis. `x[i] ← v` changes some of a variable's elements.

A `{ }` function can't call itself. Each call is a C call, and wasm's stack
is small, so loops are `⍣`, `/` and `¨` instead.

## How it works

- **The interpreter** is `src/jot.c`, in freestanding C with no libc. It has
  a native host (`src/main.c`) and a wasm one (`src/wasm.c`).
- **Parsing and running.** The lexer expands English names into glyphs.
  Each statement is evaluated straight from its tokens: arrays and
  functions are collected left to right, with operators applied as they
  come, and then the functions are applied from the right.
- **Memory** is a static heap with a free list for each power-of-two size,
  and arrays are reference counted. A fixpoint over a 140 × 140 × 6 board
  makes a lot of short-lived arrays.
- **Moving data around.** Take, drop, rotate, reverse, transpose,
  indexing, replicate and the neighbor glyphs all go through one function,
  `remap`. For each axis of the result, it lists where each element comes
  from.
