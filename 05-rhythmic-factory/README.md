# Jacket (Jordan's Racket)

A small Lisp whose macros are **powerful on purpose and unsafe on purpose**.
Written for [Day 5: Rhythmic Factory](https://adventofcode.com/2026/day/5).

The puzzle input is a row of microwave buttons:

```
[9] [*9] [/2] [1->9] [oct] [bksp]
```

The solution doesn't parse the input. It changes how Jacket *reads*, so that
the input is a Jacket program whose buttons are functions:

```lisp
;; From now on, "[" reads up to "]" and becomes a call to the `button` macro.
(set-reader-macro! #\[
  (lambda (port) `(button ,(read-until port #\]))))

;; At expansion time, `button` turns the label into a function on the display.
(defmacro button (label)
  (let ((arg (lambda (from) (string->number (substring label from)))))
    (cond ((equal? label "bksp")      '(lambda (n) (quotient n 10)))
          ((equal? label "oct")       '(lambda (n) (string->number (number->string n 8))))
          ((string-prefix? label "*") `(lambda (n) (* n ,(arg 1))))
          ...)))

(define buttons (map eval (read-all (input))))
```

After that it is a breadth-first search over at most three presses: see
[part1.jkt](part1.jkt).

Part 2 allows any number of presses, but the screen shows at most four digits,
and a press that would go past 9999 does nothing. The safety feature is a
macro wrapped around part 1's. A macro is a value, so part 1's `button` can be
kept under another name and expanded from inside the new one
([part2.jkt](part2.jkt)):

```lisp
(define unsafe-button button)

(defmacro button (label)
  `(let ((press ,(macroexpand-1 `(unsafe-button ,label))))
     (lambda (n)
       (let ((m (press n)))
         (if (> m 9999) n m)))))
```

Then a breadth-first search runs until nothing new turns up, which is quick
because the screen can show only 10,000 numbers.

## Running it

```sh
make                                # build/jacket
make wasm                           # build/jacket.wasm (~35 KB, no WASI)

./build/jacket part1.jkt < test.in  # → 4268
./build/jacket part2.jkt < test.in  # → 35332647
pbpaste | ./build/jacket part2.jkt  # the puzzle input, from the clipboard
pbpaste | node run.mjs part2.jkt    # the same, with the wasm build
```

## What makes the macros unsafe

| Feature | What it means |
| --- | --- |
| **Unhygienic macros** | `(defmacro name params body ...)` is a procedure from unevaluated arguments to code, as in Common Lisp. An expansion can capture the caller's variables: `(swap! tmp other)` with a macro that uses its own `tmp` silently does nothing. `aif` captures `it` on purpose. `gensym` makes a symbol nothing else can mention, if you want safety. |
| **Expansion overwrites the call** | A macro call is expanded the first time it is evaluated, and the expansion is written over the call site. Later evaluations skip the macro, which makes macros free in loops. Redefining a macro doesn't affect call sites that have already run. |
| **Reader macros** | `(set-reader-macro! #\c proc)` makes the reader call `(proc port)` whenever it meets `c`. `proc` reads what it likes from the port and returns any value as the datum. The program is read one form at a time, so a reader macro changes the syntax of the rest of the file, and of anything read later with `read`. `(set-reader-macro! #\c #f)` turns one off. |
| **The program can read itself** | `(read)` with no port reads the next form of the running program, which is then skipped: `(define quoted (read)) (this is not evaluated)`. |
| **Code is data, all the way** | `eval`, `macroexpand-1` and `apply` are ordinary procedures. A macro is a value (`macro?`), and `(macro params body ...)` makes one without naming it. |

## The language

The core has eight special forms. Everything else is in the prelude
([src/prelude.jkt](src/prelude.jkt)), mostly as macros written in Jacket.

| Special form | |
| --- | --- |
| `(quote x)`, `'x` | `x`, unevaluated |
| `` `x ``, `,e`, `,@e` | quasiquote, with nesting |
| `(if c a [b])` | anything but `#f` is true |
| `(define x e)`, `(define (f . params) body ...)` | at top level a global; in a body, a local |
| `(set! x e)` | assignment |
| `(lambda params body ...)` | `params` may be `(a b)`, `(a . rest)` or `args` |
| `(macro params body ...)` | a macro: a procedure from code to code |
| `(begin e ...)` | sequence |

**From the prelude:** `defmacro`, `let` (with named `let`), `let*`,
`letrec`, `cond` (with `else`), `and`, `or`, `when`, `unless`, `aif`, and
`(for ((x xs) (y ys)) body)`, which collects every combination into a list.
Also `map` (over one or more lists), `for-each`, `filter`, `foldl`,
`append-map`, `sum`, `last`, `list-ref`, `range`, `member`, `assoc`,
`distinct`, `string-prefix?`, `string-index`, `string-map`, `read-all` and
`read-until`.

**Built in (C):**

| | |
| --- | --- |
| numbers (64-bit; overflow is an error) | `+ - * quotient remainder modulo = < > <= >= min max abs number?` |
| lists | `cons car cdr cadr cddr caar caddr set-car! set-cdr! list length append reverse null? pair?` |
| equality | `eq? eqv? equal? not` |
| strings and characters | `string-length string-ref substring string-append string->list list->string string->symbol symbol->string number->string string->number char->integer integer->char string? char? symbol?`. `number->string` and `string->number` take an optional radix; `string->number` returns `#f` for a malformed number. |
| hash tables (keys compared with `equal?`) | `make-table table-ref table-set! table-has? table-count table-keys` |
| output | `display write newline print`. `print` displays its arguments, separated by spaces, then a newline. |
| input and reading | `input` (the puzzle input, as a port), `open-input-string read read-char peek-char eof-object? set-reader-macro!` |
| meta | `eval apply macroexpand-1 gensym error procedure? macro?` |

Literals: integers, `"strings"` (with `\n`, `\t`, `\"`, `\\`), `#t`, `#f`,
characters `#\a`, `#\space`, `#\newline`, `#\tab`. Comments start with `;`.
Errors name the file and line: `part1.jkt:12: error: unbound variable g`.

## How it works

`src/jacket.c` is freestanding C with no libc, with a native host
(`src/main.c`) and a wasm host (`src/wasm.c`, run by `run.mjs`). The prelude
is embedded with `xxd -i`.

- **No C recursion for Jacket calls.** The evaluator is a loop over an
  explicit stack of continuation frames (`if`, sequence, argument list,
  `define`, `set!`, macro expansion). The last form of a body is a tail call,
  so loops run in constant stack. Non-tail recursion uses the frame stack,
  which holds a million frames: `(deep 200000)` works, in wasm too.
- **Reader macros re-enter the evaluator.** The reader is C, and calls a
  reader macro by running a nested evaluation. That's the only C recursion
  that depends on the program, and it's bounded by how deeply reader macros
  call `read`.
- **Garbage collection.** Values are fixed-size cells in 64K-cell chunks. A
  mark-sweep collector runs at the evaluator's one safe point, the top of its
  loop, where everything live is on the frame stack, in the current
  expression and environment, or reachable from the globals. It waits while
  the reader is building a list or a nested evaluation is running. Marking
  uses an explicit stack. String bytes and table arrays come from a bump
  arena and are never freed.
- **Environments** are lists of frames, and a frame is an association list.
  Globals live on the symbols themselves.
- **Quasiquote** is rewritten into calls to `cons`, `append` and `list`. The
  rewritten code holds the primitives themselves rather than their names, so
  rebinding `cons` can't break it.
