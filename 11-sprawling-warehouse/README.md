# Jawk

Jordan's Awk: awk's records, fields and rules, in [Factor](https://factorcode.org)'s
syntax. Written for [Day 11: Sprawling Warehouse](https://adventofcode.com/2026/day/11).

```
VAR: total

MATCH: /^{word} {int}$/ ( name amount -- )  total + total!  drop ;
ELSE: "can't read: " $0 append . ;

END: total . ;
```

In awk, a rule is a pattern and some code. In Factor, a word is a name, a stack
effect and some code. In Jawk **a rule is a word whose name is a pattern**: when a
line matches, the pattern's captures are put on the stack and the body runs.

## It started in awk

Part 1 was first solved in plain awk, to unlock part 2 and find out what the
language would need:

```awk
BEGIN {
  acc = 2026
}

/^acc = acc \+ -?[0-9]+$/ {
  acc += $5
}


/^acc = -?[0-9]+ - acc$/ {
  acc = $3 - acc
}

/^acc = acc \+ -?[0-9]+ if acc < -?[0-9]+$/ && acc < $9 {
  acc += $5
}

/^acc = acc \+ -?[0-9]+ if acc > -?[0-9]+$/ && acc > $9 {
  acc += $5
}

/^acc = -?[0-9]+ - acc if acc < -?[0-9]+$/ && acc < $9 {
  acc = $3 - acc
}

/^acc = -?[0-9]+ - acc if acc > -?[0-9]+$/ && acc > $9 {
  acc = $3 - acc
}

END {
  print acc
}
```

Jawk answers what got in the way there:

| In awk | In Jawk |
| --- | --- |
| `\d` means the letter `d`, so a rule quietly never runs | `\d`, `\w`, `\s` and `\b` work, and `{int}` is `(-?\d+)` |
| There are no captures: count fields and use `$5` and `$9` | Captures arrive on the stack, and `MATCH::` names them |
| A line that no rule matches is skipped in silence | `ELSE:` runs for those lines |
| Every other variable is global, unless you add it as an extra parameter | `::` and `:>` make locals |
| A misspelled variable is an empty one | Variables are declared, and unknown words are errors |
| `"abc" + 1` is 1 | It's an error, with the line of the program and of the input |
| Whole numbers past 2^53 are silently rounded | That's an error too |
| macOS's awk can't sort | `sort` and `sort-by` |

## Building and running

```sh
make                 # native: build/jawk
make wasm            # build/jawk.wasm (freestanding, no WASI)

./build/jawk part1.jawk < test.in        # → 3545
./build/jawk part2.jawk < test.in        # → 40
./build/jawk -v list=1 part2.jawk test.in        # prints the ranges too
pbpaste | ./build/jawk part2.jawk                # input copied to the clipboard
pbpaste | node run.mjs part2.jawk                # same, via the wasm build
```

As in awk, input comes from the files after the program, or else from stdin.
`-e 'program'` runs a one-liner, `-F` sets the field separator, and
`-v name=value` sets a variable before the program starts:

```sh
./build/jawk -F, -e 'EACH: { $2 $1 } print ;' data.csv
```

## Part 2

Part 2 asks which starting values make the program end on 2026. `part2.jawk` runs
the input **backwards**, keeping every value `acc` could have had before each line.
There can be trillions, but they come in runs of consecutive numbers, so it keeps
ranges.

The input is itself a program, and in a concatenative language, programs are
values that you can glue together. So each rule builds a quotation that undoes its
line, and `compose` adds the line's condition to the end of it:

```
MATCH:: / if acc < {int}$/ ( limit -- )
  [ limit 1 - at-most ] allowed!  [ limit at-least ] skipped! ;

: undo-with ( undo -- ) allowed compose  skipped  2array undos push ;

MATCH:: /^acc = acc \+ {int}/ ( n -- ) [ [ n - ] map-ends ] undo-with ;
```

`END:` then reverses the list and runs it.

## The stack

Words are separated by spaces and run from left to right. Each takes its inputs
from the stack and leaves its outputs there. `!` starts a comment.

```
: square ( n -- n ) dup * ;
: hypotenuse ( a b -- c ) [ square ] bi@ + sqrt ;

BEGIN: 3 4 hypotenuse . ;        ! 5
```

`( a b -- c )` is a **stack effect**: what a word takes, and what it leaves.
Words need one, and it's checked before the program runs, through every branch and
loop:

```
: f ( a -- b ) dup ;             ! `f` should leave 1 value, but it leaves 2
BEGIN: 1 [ 2 ] when ;            ! the `quot` quotation of `when` should leave 1 fewer value
```

`::` gives the inputs names, and `:>` names the value on top of the stack. Adding
`!` to a local's or variable's name sets it:

```
:: clamp ( x low high -- x ) x low max high min ;
BEGIN: 10 :> n  n 1 + n!  n . ;  ! 11
```

`[ ... ]` is a **quotation**, code as a value. It can use the locals around it, even
after they're gone. `[| a b | ... ]` names its inputs. A word that takes one gives
its effect too, and then it can `call` it:

```
:: twice ( x quot: ( x -- x ) -- x ) x quot call quot call ;
BEGIN: 5 [ 3 * ] twice . ;       ! 45
```

A quotation that was stored somewhere can't be checked early. `call( a -- b )` says
what it should do, and checks that when it runs.

## Rules

| Form | Runs |
| --- | --- |
| `MATCH: /pattern/ ( a b -- ) ... ;` | on each line that matches, given the captures |
| `MATCH:: /pattern/ ( a b -- ) ... ;` | the same, with the captures as locals |
| `WHEN: [ test ] ... ;` | on each line where the test is true |
| `EACH: ... ;` | on every line |
| `ELSE: ... ;` | on each line that no `MATCH:` or `WHEN:` took |
| `BEGIN: ... ;` and `END: ... ;` | before the first line and after the last |
| `: name ( a -- b ) ... ;` and `:: name ( a -- b ) ... ;` | when it's called |
| `VAR: name`, `LIST: name`, `MAP: name` | declare a variable: unset, an empty array, an empty map |

All the rules that match a line run, in order. A rule's stack effect can be left
out. If its body is empty as well, it prints the line, so `MATCH: /foo/ ;` is
`grep foo`. Definitions can come in any order.

`next` skips to the next line, `exit` goes to `END:`, and `"message" die` stops the
program.

`$0` is the line, `$1` and up are its fields, `n $` is field *n*, and `NF` and `NR` count
fields and lines. `$2!` sets a field and rebuilds `$0`. The variables `FS`, `RS` and
`OFS` work as in awk. `FS` can also be a pattern, and `RS` set to `""` splits the input
at blank lines.

## Patterns

`/.../`, or `/.../i` to ignore case. They have `. * + ? {2,3} | ( ) (?: ) [a-z] [^a-z]
[[:alpha:]] ^ $ \b \d \w \s`, lazy `*?` and `+?`, and three captures with names:

| | Matches | Gives |
| --- | --- | --- |
| `{int}` | `-?\d+` | a number |
| `{num}` | `-?\d+(\.\d+)?` | a number |
| `{word}` | `\S+` | text |
| `( )` | what's inside | text (unset if that group wasn't used) |

Matching takes time proportional to the pattern's size times the text's, whatever
the pattern. A pattern that starts with a space works after `MATCH:`; elsewhere, where
`/` on its own is division, start it with `\s`.

## Values

- **Numbers** are doubles. Whole ones are exact, or the program stops.
- **Text** that looks like a number is one, as in awk: `"10" 9 >` is true.
- **Arrays**: `{ 1 2 + "a" }` runs what's inside and collects it, giving `{ 3 "a" }`.
- **Maps**: `H{ "a" 1 "b" 2 }`. They remember the order things were added. Keys are
  compared as text, so `{ 3 4 }` is a fine key. A missing key is unset.
- **Unset** is `0` as a number and `""` as text.

0, `""`, unset and empty collections are false. Tests answer 1 or 0.

## Words

| | |
| --- | --- |
| Stack | `dup drop swap over nip tuck rot -rot pick 2dup 2drop` |
| Control | `if when unless while times call call( ) next exit die` |
| Combinators | `dip 2dip keep bi tri bi* bi@ compose curry` |
| Numbers | `+ - * / mod ^ min max neg abs floor int sqrt >num` (`mod` takes the sign of the divisor) |
| Tests | `= != < > <= >= and or not between?` |
| Loops over arrays, maps and text | `each map filter reduce any? all? count sort-by` |
| Arrays | `first second last first2 push pop prefix suffix concat sort sum product minimum maximum iota clone` |
| Arrays and text | `length append reverse slice index in? empty?` |
| Maps (and `at`, `set-at`, `add-at`, `inc-at` for arrays) | `at set-at add-at inc-at delete-at key? keys values pairs` |
| Text | `match? match matches sub gsub split join ints upper lower trim >str sprintf` |
| Output | `.` (a value as you'd write it), `print` (joins an array with `OFS`), `write` (no newline), `printf`, `.s` (the stack) |

[`src/prelude.jawk`](src/prelude.jawk) has the stack effect of every one, and the
definitions of those written in Jawk.

Counting words, as in every awk tutorial:

```
MAP: counts
EACH: $0 " " split [ lower counts inc-at ] each ;
END: counts pairs [ second neg ] sort-by [ print ] each ;
```

Like awk, Jawk treats text as bytes, so `length` of `é` is 2.
