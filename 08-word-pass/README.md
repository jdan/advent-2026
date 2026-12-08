# Jratch (Jordan's Scratch)

A block language: you build programs by dragging blocks around in a
browser, and every program is also plain text. Made for
[Day 8: Word Pass](https://adventofcode.com/2026/day/8).

The puzzle grows a seed string in steps. Step N copies the N letters
starting at position N onto the end, backwards. The password is a stretch
of the result, possibly a very long way in.
[part1.jr](part1.jr) never builds the string. Every letter past the seed
is a copy of an earlier one, so `letter at (p)` follows the copies back
until it lands in the seed. That makes a start position of 10¹⁵ as quick
as one of 60.
Part 2 moves the password 10¹⁴ letters further in, so
[part2.jr](part2.jr) is part 1 with one more block:
`change start by 100000000000000`.

![The Jratch editor with part1.jr, after running it on the puzzle's example input: the output is dceacbed](screenshots/editor.jpg)

## Running it

```sh
make                              # build/jratch
make wasm                         # build/jratch.wasm (no WASI)
make ide                          # build/jratch.html, the editor

./build/jratch part1.jr < test.in # → dceacbed
pbpaste | ./build/jratch part1.jr # the puzzle input, from the clipboard
./build/jratch part2.jr < test.in # → edebcaac
pbpaste | node run.mjs part1.jr   # the same, with the wasm build
open build/jratch.html            # the editor (it opens part1.jr the first time)
node roundtrip.mjs part1.jr       # check that text → blocks → text is the same
```

## The editor

`build/jratch.html` is one file with the interpreter inside it, so it opens
straight from the disk.

- **Drag blocks** from the palette on the left. Stack blocks snap below
  another block or into a C block's mouth, and reporters drop into slots.
  Dragging a block takes the blocks below it too. To delete blocks, drop
  them back on the palette.
- **Click a slot** to type in it. A variable's name is edited in place.
- **Make a block** (under My Blocks) asks for a name like
  `say hello to (who)`, and puts its `define` on the canvas.
- **The code panel** always shows the program as text. Edit it, then
  press *Apply to blocks* (or Ctrl+S) to turn it back into blocks.
- **Run** (Ctrl+Enter) runs the program on the *Input* panel, all at once.
  It runs in a worker, so *Stop* works even on a `forever`.
- **Step** (F10) runs one block and pauses. The block that runs next is
  outlined, and the *Variables* panel shows every variable and list, plus
  the inputs of the custom block that's running.
- **Animate** steps by itself, from 1 to 10,000 blocks a second (the
  *Speed* slider). Press Step to pause it, Animate to carry on, or Run to
  finish at full speed. Changing the program stops it.
- **The look** is Windows 98: square blocks with a two-pixel bevel, hat
  blocks as title bars, sunken text boxes, and comments as tooltips.
- **Save** downloads the program as a `.jr` file, and **Open** loads one.
  The editor also keeps your program and input in the browser between
  visits.

## The text

The text is what the editor saves, so it carries the layout too: each
script starts with `@ x y`, where it sits on the canvas. After that, one
block per line:

```
@ 40 40
when run
ask and wait
set seed to answer
repeat until <(length of seed) > 100>
  set seed to (join seed seed)
end
say seed

@ 520 40
define greet (who)
// a comment block
say (join "Hello, " who)
```

- **Reporters** go in round brackets, `(join a b)`, and **true-or-false
  blocks** in angle brackets, `<a = b>`. An angle bracket groups when it's
  touching what's inside it, and compares when it has spaces around it:
  `<(a) < (b)>`.
- **Lists** are written in square brackets: `add 5 to [things]`.
- **Plain things** need no brackets: a number `5`, text `"hello"`, or a
  variable `seed`.
- **Nothing has precedence.** `(a + b * c)` is an error; write
  `(a + (b * c))`, which is how the blocks nest anyway.
- **C blocks** end with `end`, and `if` can have an `else`. Indenting is
  optional (the editor writes it).
- **`// text`** is a comment block.

## Blocks

| | |
| --- | --- |
| Events | `when run`: the program starts here. Several `when run` scripts run one after another, top to bottom. |
| Control | `if <> then`, `if <> then … else`, `repeat (10)`, `repeat until <>`, `for i from (1) to (10)` (it counts down if the start is bigger), `forever`, `stop this script` (returns from a custom block), `stop all` |
| Looks | `say ()`: print a line |
| Sensing | `ask and wait`: read the next line of input into `answer` |
| Operators | `+ - * /`, `mod`, `round`, `floor of`, `ceiling of`, `sqrt of`, `abs of`, `< = >`, `and`, `or`, `not`, `join`, `letter (1) of ()`, `letters (2) to (4) of ()`, `length of ()`, `() contains ()` |
| Variables | `set x to ()`, `change x by ()`, and a variable as a reporter |
| Lists | `add () to [list]`, `delete (1) of [list]`, `delete all of [list]`, `insert () at (1) of [list]`, `replace item (1) of [list] with ()`, `item (1) of [list]`, `length of [list]`, `[list] contains ()` |
| My Blocks | `define name (input)`, and the new block itself |

As in Scratch:

- **Values are numbers or text.** Text that looks like a number works as
  one, and `=`, `<` and `>` compare as numbers when they can and as text
  otherwise, ignoring case.
- **Variables and lists are global.** A custom block's inputs are its only
  local names.
- **Custom blocks don't return values.** To get a result out, set a
  variable, as `letter at (p)` sets `found`.
- **Positions start at 1**, and an out-of-range `letter` or `item` is
  empty.

Numbers are doubles. They print as integers when they are one, and
otherwise with up to ten decimals, so `0.1 + 0.2` prints `0.3`.

## How it works

- **The interpreter** is `src/jratch.c`, in freestanding C with no libc,
  with a native host (`src/main.c`) and a wasm one (`src/wasm.c`).
- **The block list.** Every block is listed once, in the `SPECS` X-macro,
  with its spec text (`letter %n of %s`). The parser matches each line
  against those specs. The editor draws its palette from the same list
  (`jratch --specs`, or the wasm's `jratch_blocks`).
- **Text and blocks.** The editor turns text into blocks with the wasm
  parser (`jratch --json`, or `jratch_parse`), so there's one grammar. It
  turns blocks back into text with the printer in `ide/core.js`.
  `roundtrip.mjs` checks the two agree.
- **Running scripts** uses an explicit stack of frames: loops, and calls to
  custom blocks. So recursion doesn't use the C stack, and 10,000 calls
  deep is fine in wasm. It also means a run can stop between any two
  blocks: `jratch_step(n)` runs n blocks and returns the next one's number
  (its place in the file), which the editor numbers the same way when it
  draws them.
