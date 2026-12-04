# Jean (Jordan's Lean)

A language whose programs are **academic papers**. A Jean program is a LaTeX
file:

- `pdflatex` typesets it as a paper, with definitions, lemmas, theorems and
  proofs.
- `jeanc` compiles the same file to a [Lean 4](https://lean-lang.org/) proof.

Lean then checks every proof in the paper and evaluates the answer on the
puzzle input. Written for [Day 4: Perilous Pier](https://adventofcode.com/2026/day/4).

**Read the solution: [part1.pdf](part1.pdf).** It's four pages long. Its
corollary proves that the answer it computes really is the fewest
instructions.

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
def «period» («p» : Nat) («s» : (List Char)) : Prop :=
  (∀ «i», «i» < (List.length «s») → (∀ «j», «j» < (List.length «s») →
    ((«i» % «p» = «j» % «p») → («compat» (List.getD «s» «i» default) (List.getD «s» «j» default)))))
instance («p» : Nat) («s» : (List Char)) : Decidable («period» «p» «s») := by unfold «period»; infer_instance

def «cost» («s» : (List Char)) :=
  (Jean.least 1 ((List.length «s») + 1) (fun «p» => («period» «p» «s»)))

theorem «cost_optimal» :
    (∀ «s» : (List Char), (((List.length «s») ≥ 1) → ... )) := by
  grind [«cost», Jean.least_le, Jean.least_min, Jean.least_found, length_period]  -- part1.tex:194
```

## Running it

```sh
make                                # build/jeanc (the compiler)
make wasm                           # build/jeanc.wasm (~60 KB, no WASI)

./jean part1.tex < test.in          # check every proof, then print the answer → 16
pbpaste | ./jean part1.tex          # the puzzle input, from the clipboard
pbpaste | ./jean --pedantic part1.tex   # ... and re-check with three more kernels
./jean --pdf part1.tex              # typeset part1.pdf

./build/jeanc part1.tex < test.in   # just the Lean, on stdout
node jeanc.mjs part1.tex < test.in  # the same, with the wasm compiler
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

On the example, that's 16 theorems resting on 4,817 declarations. The whole
`--pedantic` run takes about 5 seconds. The toolchain also ships `lean4lean`, a kernel written in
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
| a `fact` with `\label{fact:min}` | the prelude's lemmas about `\min` |
| `\Verify{\cost(\texttt{???}) = 1}` | `theorem verify_N : cost "???".toList = 1 := by decide` |
| the `answer` environment's display | `#eval`, on the puzzle input |

A definition environment can define several things: every formula in it that
contains `\defeq` or `\defiff` becomes a definition. `\Follows{def:canon}`
unfolds all of them.

### Formulas

| Notation | Meaning |
| --- | --- |
| `\N`, `\Sigma`, `T^*` | types: natural numbers, characters, lists of `T` |
| `\forall x \in T.\;`, `\forall i, j < n.\;`, `\forall p \ge 1.\;` | for all (the body runs to the end of the formula or bracket) |
| `\exists w \in T.\;`, `\exists i < n.\;` | there exists |
| `\iff`, `\implies`, `\lor`, `\land`, `\lnot` | logic, loosest first |
| `=`, `\ne`, `<`, `\le`, `>`, `\ge`, `\in` | comparisons. They chain: `1 \le p \le n` |
| `a \equiv b \pmod{m}`, `a \bmod m`, `m \mid n` | modular arithmetic |
| `+`, `-`, `\cdot` | arithmetic on ℕ (`-` stops at 0, as in Lean) |
| `\|s\|`, `s_i`, `s_{e}` | length, and the character at position `i` (from 0) |
| `\texttt{r}`, `\texttt{rgb}` | a character, a string |
| `\min\{ x \in [a, b] \mid P \}`, `\min\{ x < n \mid P \}` | the least `x` in range with `P`, or one past the end if there's none |
| `\sum_{x \in S} e` | sum over a list |
| `\langle e \mid k < n \rangle` | the list `e(0), …, e(n − 1)` |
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
| `\Compute` | This follows by direct computation. | `decide` |
| `\Lean{tactic}` | the tactic, small and grey | the tactic |

`\Follows` does most of the work. Its labels pick the definitions to unfold
and the lemmas to use, and Lean's `grind` finds the proof. That works because
the paper breaks the argument into small lemmas. When `grind` can't find a
proof, the error points at the step's line in the paper:

```
part1.tex:183: Paper.lean:157:4: error: `grind` failed
```

`\Minimality` exists because `grind` can't instantiate "nothing below the
minimum satisfies P" at a particular number by itself.

## How it works

`jeanc` is freestanding C with no libc, built the same way as the other days:

- the core is `src/jean.c`
- there are two hosts: `src/main.c` (native) and `src/wasm.c`
- the Lean prelude is embedded with `xxd -i`

It makes two passes over the paper:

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
`jeanc`'s involvement.

The bounded minimum is the only search. `Jean.least lo hi P` tries
`lo, lo + 1, …` and returns the first number that satisfies `P`, or `hi`. The
prelude proves three facts about it by induction: it lies in range; nothing
before it satisfies `P`; and it satisfies `P` if it is below `hi`. That's
enough for every theorem in the paper.
