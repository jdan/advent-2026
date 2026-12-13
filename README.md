## Advent of Code 2026

Coding agents made everything weird, and while many use [Advent of Code](https://adventofcode.com/) as an excuse to write code by hand, I am sprinting _towards_ the horrors by not only not writing the code, but having LLMs writing code in a new language that I design each day.

I wrote more about this experiment here: https://notes.jordanscales.com/advent-of-code-2026

Previous years' solutions can be found in [jdan/adventofcode](https://github.com/jdan/adventofcode)

### AI details

Each day's directory has a small programming language built for that puzzle,
a README covering the language, and the solution written in it.

Rules of the game:

- Interpreters/compilers are written in C, with no dependencies.
- Fast builds (each one compiles in well under a second).
- Each one has to build to WebAssembly too.

| Day | Directory | Language |
| --- | --- | --- |
| 1 | [01-dusty-shed](01-dusty-shed/) | アレイラング (ARRAYLANG), an array language in katakana |
| 2 | [02-fulminating-farmland](02-fulminating-farmland/) | NINELIVES, a concatenative language with a nine-slot stack |
| 3 | [03-foggy-forest](03-foggy-forest/) | TreeScript, a Lua-flavoured language that compiles to Game Boy Advance cartridges |
| 4 | [04-perilous-pier](04-perilous-pier/) | Jean (Jordan's Lean), LaTeX papers that compile to Lean proofs (read [part 1](04-perilous-pier/part1.pdf) and [part 2](04-perilous-pier/part2.pdf), which cites it) |
| 5 | [05-rhythmic-factory](05-rhythmic-factory/) | Jacket (Jordan's Racket), a Lisp with unhygienic macros and reader macros, where the puzzle input is read as code |
| 6 | [06-obscured-airfield](06-obscured-airfield/) | Jalltalk (Jordan's Smalltalk), where everything is an object and every operation a message, written in Standard ML's syntax |
| 7 | [07-lava-flows](07-lava-flows/) | miniJanren (Jordan's miniKanren), logic programming in TI-BASIC |
| 8 | [08-word-pass](08-word-pass/) | Jratch (Jordan's Scratch), a block language with a drag-and-drop editor in the browser, whose programs are also text |
| 9 | [09-peaceful-parlor](09-peaceful-parlor/) | Jot, an APL that you can write in glyphs or in English |
| 10 | [10-icy-expanse](10-icy-expanse/) | JOOP (Jordan's OOP), Ruby with abstract classes, interfaces and `final`, which draws its own class diagrams |
| 11 | [11-sprawling-warehouse](11-sprawling-warehouse/) | Jawk (Jordan's Awk), awk's rules and fields in Factor's syntax, with stack effects checked before it runs |
| 12 | [12-unfathomable-workshop](12-unfathomable-workshop/) | Luaj, Lua's syntax compiled to Core Erlang, where values never change and processes share nothing |

Puzzle inputs (`input.txt`, `puzzle-input.in`) are gitignored, because Advent of Code asks that inputs not be shared.
