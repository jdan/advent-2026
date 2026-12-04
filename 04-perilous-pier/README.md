# Jean (Jordan's Lean)

A language whose programs are **academic papers**. A Jean program is a LaTeX
file:

- `pdflatex` typesets it as a paper, with definitions, lemmas, theorems and
  proofs.
- `jeanc` compiles the same file to a [Lean 4](https://lean-lang.org/) proof.

Lean then checks every proof in the paper and evaluates the answer on the
puzzle input. Written for [Day 4: Perilous Pier](https://adventofcode.com/2026/day/4).

**Read the solutions: [part1.pdf](part1.pdf) and [part2.pdf](part2.pdf).**
Each is four pages long, and each ends with a corollary proving that the
answer it computes really is the fewest instructions.

Part 2 is a sequel that **cites** Part 1, as one paper cites another. Its
bibliography lists Part 1, and references like "[1, Theorem 14]" carry Part 1's
real numbers. In Lean, `Part2` imports the `Part1` module, so a citation uses
Part 1's checked proof. Part 2 joins the input into one barcode of about 24,000
characters, where Part 1's all-pairs period test is far too slow. It proves
that a faster test accepts exactly the same periods
(`\Follows{def:fits, part1:def:period, …}`), and computes the answer that way
in about two seconds.

```latex
\begin{definition}[Period]\label{def:period}
A number $p$ is a \emph{period} of $s$ if any two positions that are the same
distance into a block of $p$ are compatible:
\[ p \period s \defiff \forall i, j < |s|.\; i \equiv j \pmod{p} \implies s_i \compat s_j
   \qquad (p \in \N,\ s \in \Sigma^*). \]
\end{definition}

\begin{definition}[Cost]\label{def:cost}
\[ \cost(s) \defeq \min\{\, p \in [1, |s|] \mid p \period s \,\} \qquad (s \in \Sigma^*). \]
\end{definition}

\begin{theorem}[The cost is the least period]\label{thm:cost-optimal}
\[ \forall s \in \Sigma^*.\; |s| \ge 1 \implies \cost(s) \period s \land 1 \le \cost(s)
   \land \forall q < \cost(s).\; q \ge 1 \implies \lnot (q \period s) \]
\end{theorem}
\begin{proof}
By \JRef{lem:length-period} the minimum is taken over a non-empty set.
\Follows{def:cost, fact:min, lem:length-period}
\end{proof}
```

`jeanc` turns that into:

```lean
def «period» («p» : Nat) («s» : (Array Char)) : Prop :=
  (∀ «i», «i» < (Array.size «s») → (∀ «j», «j» < (Array.size «s») →
    ((«i» % «p» = «j» % «p») → («compat» (Jean.nth «s» «i») (Jean.nth «s» «j»)))))
instance («p» : Nat) («s» : (Array Char)) : Decidable («period» «p» «s») := by unfold «period»; infer_instance

def «cost» («s» : (Array Char)) :=
  (Jean.least 1 ((Array.size «s») + 1) (fun «p» => («period» «p» «s»)))

theorem «cost_optimal» :
    (∀ «s» : (Array Char), (((Array.size «s») ≥ 1) → ... )) := by
  grind [Part1.«cost», Jean.least_le, Jean.least_min, Jean.least_found, Part1.«length_period»]  -- part1.tex:201
```

## Running it

```sh
make                                # build/jeanc (the compiler)
make wasm                           # build/jeanc.wasm (~60 KB, no WASI)

./jean part1.tex < test.in          # check every proof, then print the answer → 16
./jean part2.tex < test2.in         # part 2's example (it has its own) → 16
pbpaste | ./jean part2.tex          # the puzzle input, from the clipboard
pbpaste | ./jean --pedantic part2.tex   # ... and re-check with three more kernels
./jean --pdf part2.tex              # typeset part1.pdf, then part2.pdf

./build/jeanc part1.tex < test.in   # just the Lean module, on stdout
node jeanc.mjs part1.tex < test.in  # the same, with the wasm compiler
./build/jeanc --library part1.tex   # the module without the answer, as part2 imports it
./build/jeanc --prelude             # the Jean prelude module
```

`./jean` needs [elan](https://github.com/leanprover/elan). The
`lean-toolchain` file pins Lean 4.36.0, which elan downloads on first use. No
Mathlib is needed: the Jean prelude (`src/prelude.lean`) is a page of plain
Lean. `--pdf` needs a TeX distribution (BasicTeX is enough). The PDF doesn't
depend on the input, so it's safe to commit.

### How strict is "checked"?

Without flags, `./jean` already:

1. compiles the paper with Lean, with **warnings as errors**, so a `sorry` or a
   deprecated lemma stops the build;
2. requires every theorem to depend only on **Lean's three standard axioms**
   (`propext`, `Classical.choice`, `Quot.sound`), checked with
   `#print axioms`. This rules out `sorry`, `native_decide`
   (`Lean.ofReduceBool`) and anything that trusts the compiler;
3. proves each `\Verify` line with `decide`, so the kernel itself evaluates
   the example. The `#eval` of the final answer does use the compiler, but the
   theorems say what that computation means.

`--pedantic` then re-checks the compiled proofs with every independent checker
that ships in the Lean 4.36 toolchain:

| Checker | What it is |
| --- | --- |
| `leanchecker` | replays every declaration through Lean's kernel, from the `.olean` |
| `leanchecker-paranoid` | the same, with the kernel's extra sanity checks |
| `nanoda` | an independent type checker [written in Rust](https://github.com/ammkrn/nanoda_lib). It reads the theorems through `leanexport`, with **only the three standard axioms permitted** |

On part 2's example, that's 29 theorems (16 from part 1, 13 from part 2)
resting on 5,070 declarations. The whole `--pedantic` run takes about 8
seconds. The toolchain also ships `lean4lean`, a kernel written in
Lean, but its build in 4.36.0 can't read 4.36.0 `.olean` files ("incompatible
header"), so it isn't used. nanoda needs its Nat and String extensions turned
on: it refuses any export that contains a numeric literal otherwise.

## The language

A Jean program is an ordinary LaTeX document that uses `\usepackage{jean}`.
`jeanc` ignores the prose and reads only these parts:

| In the paper | In Lean |
| --- | --- |
| `\JeanRelation{\compat}{\asymp}` | `a \compat b` is `compat a b` (typeset as a ≍ b) |
| `\JeanFunction{\cost}{cost}` | `\cost(s)` is `cost s` (typeset as cost(s)) |
| `\newcommand{\unk}{\texttt{?}}` | expanded inside formulas |
| a `definition` with `\[ \f(x, y) \defeq e \qquad (x \in T, y \in U) \]` | `def f (x : T) (y : U) := e` |
| ... with `x \r y \defiff P` | `def r ... : Prop := P`, plus a `Decidable` instance |
| a `lemma`, `theorem` or `corollary` with one display `\[ P \]` and a `\label{lem:name}` | `theorem name : P` |
| the `proof` after it | the tactic proof, one tactic per step |
| a `fact` with `\label{fact:min}` | the prelude's lemmas about `\min`. Also `fact:min-congr` (equivalent conditions have equal minimums) and `fact:div` (division and remainders) |
| `\JeanCite{part1}` | `import Part1`: labels in `part1.tex` become `part1:lem:x` |
| `\Verify{\cost(\texttt{???}) = 1}` | `theorem verify_N : cost (Jean.str "???") = 1 := by decide` |
| the `answer` environment's display | `#eval`, on the puzzle input |

A definition environment can define several things: every formula in it that
contains `\defeq` or `\defiff` becomes a definition. `\Follows{def:canon}`
unfolds all of them.

### Formulas

| Notation | Meaning |
| --- | --- |
| `\N`, `\Sigma`, `T^*` | types: natural numbers, characters, arrays of `T` |
| `\forall x \in T.\;`, `\forall i, j < n.\;`, `\forall p \ge 1.\;` | for all (the body runs to the end of the formula or bracket) |
| `\exists w \in T.\;`, `\exists i < n.\;` | there exists |
| `\iff`, `\implies`, `\lor`, `\land`, `\lnot` | logic, loosest first |
| `=`, `\ne`, `<`, `\le`, `>`, `\ge`, `\in` | comparisons. They chain: `1 \le p \le n` |
| `a \equiv b \pmod{m}`, `a \bmod m`, `m \mid n` | modular arithmetic |
| `+`, `-`, `\cdot`, `\lfloor a / b \rfloor` | arithmetic on ℕ (`-` stops at 0, as in Lean) |
| `\|s\|`, `s_i`, `s_{e}` | length, and the character at position `i` (from 0) |
| `\texttt{r}`, `\texttt{rgb}` | a character, a string |
| `\min\{ x \in [a, b] \mid P \}`, `\min\{ x < n \mid P \}` | the least `x` in range with `P`, or one past the end if there's none |
| `\sum_{x \in S} e` | sum over a list |
| `\langle e \mid k < n \rangle` | the array `e(0), …, e(n − 1)` |
| `s \cat t`, `\Concat_{x \in S} e` | concatenation, of two strings or of a whole list |
| `\begin{cases} a & \text{if } c \\ b & \text{otherwise} \end{cases}` | if-then-else |
| `\Input` | the puzzle input, as a list of lines |

Spacing (`\,` `\;` `\quad` ...), `\left`/`\right`, and line breaks (`&`, `\\`,
`\begin{aligned}`) are ignored, so long statements can be laid out normally.
In a definition, a `\quad` or `\qquad` ends the formula and introduces the
parameter types.

### Proof steps

Each step macro prints as a sentence in the PDF and compiles to one Lean
tactic. Any other prose in a proof is for the human reader.

| Step | Prints | Lean |
| --- | --- | --- |
| `\Let{s, p}` | Fix *s, p*. | `intro s p` |
| `\Assume{p \ge 1}` | Assume *p ≥ 1*. | `intro (_ : p ≥ 1)`, which checks that the assumption is the right one |
| `\Take{w}{\canon(s, p)}` | Take *w = canon(s, p)*. | `refine ⟨canon s p, ?_⟩` |
| `\Split` | We prove each direction in turn. | `constructor`, then one `\item` per goal |
| `\Follows{def:a, lem:b}` | This follows from Definition 2 and Lemma 5. | `grind [a, b]` |
| `\Minimality{i}` | By the minimality of min (Fact 5), *i* does not satisfy its condition. | the prelude's minimality lemma, at *i* |
| `\Apply{lem:x}{j = i - p}` | We apply Lemma 10 with *j = i − p*. | `have := x (j := i - p)`; the lemma's hypotheses stay as premises for the next step |
| `\Compute` | This follows by direct computation. | `decide` |
| `\Lean{tactic}` | the tactic, small and grey | the tactic |

`\Follows` does most of the work. Its labels pick the definitions to unfold
and the lemmas to use, and Lean's `grind` finds the proof. That works because
the paper breaks the argument into small lemmas. When `grind` can't find a
proof, the error points at the step's line in the paper:

```
part2.tex:181: Part2.lean:79:4: error: `grind` failed
```

`\Minimality` exists because `grind` can't instantiate "nothing below the
minimum satisfies P" at a particular number by itself. `\Apply` exists for a
similar reason: `grind` won't instantiate a lemma at a computed position such
as `i − p` unless it is told to.

## How it works

`jeanc` is freestanding C with no libc, built the same way as the other days:

- the core is `src/jean.c`
- there are two hosts: `src/main.c` (native) and `src/wasm.c`
- the Lean prelude is embedded with `xxd -i`

Each paper is a Lean module, `part2.tex` → `Part2.lean`, that imports the
prelude module `Jean` and the papers it cites. A cited paper is read for its
notation and labels, through the host's `plat_read`. `./jean` builds it on
its own with `--library` (without an answer) and checks it first.

It makes two passes over each paper:

1. **Notation.** It collects `\JeanRelation`, `\JeanFunction` and argument-free
   `\newcommand`s from anywhere in the file.
2. **The document.** It walks the environments in order:
   - It translates each formula by recursive descent straight into Lean
     source, expanding macros as it tokenises.
   - Every compound expression is parenthesised, so Lean never has to guess
     the precedence.
   - Each generated line ends with a `-- part1.tex:N` comment. `./jean` uses
     these comments to point Lean's errors back at the paper.

`jean.sty` defines the same macros for LaTeX, so the paper typesets without
`jeanc`'s involvement. `\JeanCite{part1}` uses `xr-hyper` to read Part 1's
`.aux` file, which is how "[1, Theorem 14]" knows that it is Theorem 14. A
paper restates the notation it uses from the paper it cites, so that it
typesets on its own.

The bounded minimum is the only search. `Jean.least lo hi P` tries
`lo, lo + 1, …` and returns the first number that satisfies `P`, or `hi`. The
prelude proves three facts about it by induction: it lies in range; nothing
before it satisfies `P`; and it satisfies `P` if it is below `hi`. That's
enough for every theorem in the paper.

## Bonus: part 1 in アレイラング

For fun, here is part 1 in [day 1's array language](../01-dusty-shed/). It has
no loops, functions, nested arrays, modulo, "not equal" or filtering, so the
whole puzzle becomes one big flat vector: every readable position against
every period at once.

```
※ Day 4 part 1 in アレイラング. ヨ reads only integers, so feed it
※ colours as digits (? → 0, r o y g b v → 1–6) with 7 ending each line.

いろ ハ ヨ
なが ハ カ いろ
おわり ハ いろ = 7
ぎょう ハ (+ヽ おわり) - おわり
はじめ ハ マヽ おわり * 1 + ナ なが
いち ハ (ナ なが) - はじめ
ぴ ハ マー いち
べ ハ 1 + ぴ

※ keep only readable colours (no filter verb: grade down a 0/1 mask, take)
のこす ハ (いろ > 0) * 1 - おわり
こ ハ +ー のこす
え ハ こ ト ダ のこす
いろ ハ いろ イ え
ぎょう ハ ぎょう イ え
いち ハ いち イ え

※ every readable position × every period 1..ぴ
ぜん ハ ナ こ * ぴ
ど ハ ぜん - こ * ぜん % こ
しゅう ハ 1 + ぜん % こ
い ハ いち イ ど
くみ ハ い - しゅう * い % しゅう
ぐ ハ くみ + べ * しゅう + べ * ぎょう イ ど

※ sort by (line, period, class, colour); a class is bad if neighbours differ
そ ハ ソ (いろ イ ど) + 8 * ぐ
ぐ ハ そ % 8
し ハ そ - 8 * ぐ
だめ ハ ((¯1 ド ぐ) = 1 ド ぐ) * 1 - (¯1 ド し) = 1 ド し
だめ ハ (+ー だめ) ト ((1 ド ぐ) % べ) イ ダ だめ

※ cost = 1 + the run of bad periods at the start of each line
ぎょうすう ハ +ー おわり
きゅう ハ ナ ぎょうすう * ぴ
ぎょう ハ きゅう % ぴ
しゅう ハ 1 + きゅう - ぴ * ぎょう
よい ハ 0 = (しゅう + べ * ぎょう) カ だめ
るい ハ +ヽ よい
ぎょうすう + +ー るい = (るい - よい) イ ぴ * ぎょう
```

`ヨ` reads only integers, so the shell turns colours into digits first (`?` → 0,
`r o y g b v` → 1–6, and 7 ends each line). The program runs straight out of
this README:

```sh
sed -e 's/./& /g' -e 's/$/7/' test.in | tr 'roygbv?' '1234560' |
  ../01-dusty-shed/build/arl <(awk '/^## Bonus/{b=1} b&&/^```$/{if(f)exit; f=1; next} f' README.md)
```

It prints 16 for `test.in` and 31 for `test2.in`, matching a brute-force check.
Joining `test2.in` into one line (`tr -d '\n'` first) gives part 2's 16. The
real part 2 barcode won't fit, though: about 24,000 positions times 24,000
periods is far more than the interpreter's 32 MB arena.

Tricks, since the language is so small:

- **Line and column without loops.** A sum scan of the 7s (`+ヽ`) numbers the
  lines. A max scan of the 7s' positions (`マヽ`) finds where each line starts.
- **Filtering without a filter verb.** Grade a 0/1 mask down and take as many
  as there are 1s: `(+ー m) ト ダ m`. The grade is stable, so order survives.
- **Modulo from floor division:** `a - b * a % b`.
- **The period test is a sort.** Sort on (line, period, column, colour). A
  period fails wherever two neighbours share a column but differ in colour.
  "Not equal" is `1 - (a = b)`.
- **The least period without grouping.** A line's cost is 1 plus the number of
  failing periods before its first good one. Those are the places where a
  running count of good periods hasn't moved since the line began.
- **`ー` is the reduce adverb**, so a variable can't be named `ぴー`.
