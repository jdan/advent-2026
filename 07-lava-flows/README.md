# miniJanren (Jordan's miniKanren)

Logic programming, as in [miniKanren](http://minikanren.org/), written in
TI-BASIC. Made for [Day 7: Lava Flows](https://adventofcode.com/2026/day/7).

The input is a list of instructions for finding places, in no particular
order:

```
SHOVEL is between F and C
C is -91,+60 from D
F is at 9960,13817
...
```

The solution doesn't follow them step by step. Each line is an equation
about the places in it, and the solver works out the rest
([EQN.jan](EQN.jan)):

```
:Rel EQN(S)
:Conde
:S=N+" is at "+A+","+B
:expr(N)={expr(A),expr(B)}
:Or
:S=N+" is "+A+","+B+" from "+M
:expr(N)={X,Y}
:expr(M)={P,Q}
:X=P+expr(A)
:Y=Q+expr(B)
:Or
:S=N+" is between "+M+" and "+M2
:expr(N)={X,Y}
:expr(M)={P,Q}
:expr(M2)={P2,Q2}
:2X=P+P2
:2Y=Q+Q2
:End
:End
```

`S=N+" is at "+A+","+B` is not a string concatenation. It's an equation,
and with S known it's a pattern match that finds N, A and B. On a
calculator, `expr("A")` is the variable A; here, in a `Run`, `expr(N)` is
the logic variable for the place named N, the same one in every line that
mentions it. `2X=P+P2` holds whichever of X, P and P2 are unknown.

[part1.jan](part1.jan) posts every line, then asks where the shovel is:

```
:prgmEQN
:Run 9999,L
:LINE(L)
:End
:Run 1,X,Y
:For(I,1,dim(L))
:EQN(L(I))
:End
:expr("SHOVEL")={X,Y}
:End
:Disp toString(X)+","+toString(Y)
```

[part2.jan](part2.jan) is the same, with `expr("X")`. As on the calculator,
`prgmEQN` runs another program, `EQN.jan`, so the parts share the
relation.

Part 2's input can't be solved by following the instructions forwards, as
a Prolog-style search would. Some places are mentioned but never placed:

```
A is at 0,0
C is between A and B
B is +4,+2 from C
X is +0,+1 from B
```

Nothing says where B is, and no one line is enough to work it out: the two
in the middle each have two unknowns. Together they say 2C = A + B and
B = C + (4,2), so C is (4,2), B is (8,4), and X is 8,5. An equation with
two unknowns waits until no other goal can make progress. Then the solver
makes one unknown an expression in the others (B = 2C − A) and carries on.
That's Gaussian elimination, done one equation at a time.

## Running it

```sh
make                               # build/janren
make wasm                          # build/janren.wasm (no WASI)

./build/janren part1.jan < test.in # → 10185,13797
pbpaste | ./build/janren part1.jan # the puzzle input, from the clipboard
pbpaste | ./build/janren part2.jan # where X is
pbpaste | node run.mjs part2.jan   # the same, with the wasm build
```

## Logic

| | |
| --- | --- |
| `:Rel NAME(A,B)` … `:End` | A relation. Each line of the body is a goal, and the relation holds when they all do. Every name in the body is a logic variable, fresh for each call. |
| `:Run n,X,Y` … `:End` | Ask for up to n answers. With `Run 1`, X and Y get the first answer's values; with more, each gets a list `{…}` of them. `Ans` is the number of answers found. In the body, a name that already has a value outside is that value, and other names are fresh. |
| `:Conde` … `:Or` … `:End` | One of the blocks holds. Each is tried in turn. |
| `:A=B` | A and B are equal. See below. |
| `:A≠B`, `<`, `>`, `≤`, `≥` | Checked once both sides are known. |
| `:NAME(X,Y)` | A goal using a relation. |
| `:LINE(S)` | S is a line of the puzzle input. |
| `:Fail` | No answers. |
| `:For(I,1,N)` … `:End` | The goals hold for every I from 1 to N. |
| `expr("NAME")` | In a `Rel` or `Run`, the logic variable for that name, made the first time it's asked for and the same everywhere in the `Run`. These are apart from the names written in the program, so `expr("X")` isn't the Run's own X. (Outside, it's the TI-BASIC variable, as on the calculator.) |
| `L(I)` | In a `Rel` or `Run`, an element of a list from outside. |
| `:Table NAME` | Remember NAME's first answer for each set of known arguments, so a relation that's used many times with the same arguments is only searched once. This is Prolog's tabling, for relations that are functions of their known arguments. |

**`=` is a constraint.** It always means "these are equal", and what that
does depends on what is known:

- Plain values and variables **unify**, as in miniKanren: `{X,2}={1,Y}`.
- **Arithmetic is solved**: `3X+1=10` gives X=3, and `2X=P+Q` gives
  whichever of X, P and Q is missing. With more than one unknown, a linear
  equation is solved for one of them in terms of the others, so
  simultaneous equations work: `X+Y=10` and `X-Y=4` give 7 and 3. This is
  Prolog's CLP(Q). Numbers are exact fractions (`1/3+1/6` is `1/2`).
- **A string equation with unknowns is a pattern match** against the known
  side. With several unknowns next to each other there is more than one
  way, and each is an answer, like miniKanren's `appendo`:
  `Run 10,A,B:"abc"=A+B:End` finds 4.
- **`expr(` and `toString(` run backwards**: `X=expr(A)` gives A when X is
  known, as well as X when A is.
- **An equation that can't be decided yet waits** until its variables are
  bound, then is tried again. So goals can come in any order: the pattern
  `S=N+" is at "+A+","+B` can come before `LINE(S)`.

## TI-BASIC

Outside `Rel` and `Run` it's TI-BASIC, as on a TI-83: `:` or a new line
between statements, `→` (or `->`) to store, `Disp`, `If`, `If`/`Then`/
`Else`/`End`, `For(I,1,10)`, `While`, `Repeat`, `Stop`, `Ans`, lists
`{1,2,3}` and `L(2)`, `and`, `or`, `xor`, `not(`, and `prgmNAME`, which
runs `NAME.jan` from the same directory. The functions are `sub(`,
`length(`, `inString(`, `expr(`, `toString(`, `int(`, `abs(` and `dim(`.
`≠ ≤ ≥ →` and the negative sign `⁻` can be typed, or written `!= <= >= ->`
and `-`.

As on the calculator:

- Names are at most 8 capital letters.
- `2X` is 2 times X.
- A closing `)`, `}` or `"` can be left off at the end of a line.
- A line that's only a string is the usual way to leave a comment, in a
  `Rel` or `Run` too, and `//` works as well. A comment can't contain a
  `"`.
- Errors look like the calculator's: `part1.jan:12: ERR:DATA TYPE (+ joins
  two strings, not a number)`.

## How it works

`src/janren.c` is freestanding C with no libc, with a native host
(`src/main.c`) and a wasm host (`src/wasm.c`, run by `run.mjs`).

- **The search is depth-first**, like Prolog's and unlike miniKanren's
  interleaving. Bindings go on a trail, and each choice point (a `Conde`, a
  `LINE`, a string that splits more than one way) records the trail, the
  constraint store and the continuation, which is the goals still to do, as
  a linked list. Backtracking undoes the trail back to the newest choice
  point and takes its next alternative. The search never recurses in C, so
  deep recursion is fine in wasm.
- **No garbage collector.** Everything the search allocates goes on a heap
  that is reset to the choice point's mark on backtracking, as the WAM does,
  so a failed branch frees itself. Answers and tables are copied to a
  separate arena that is kept.
- **Waiting constraints** are kept on watch lists, one on each of their
  unknowns. Binding a variable puts the constraints waiting on it back in
  front of the continuation, to be tried again. Watch lists go on the trail
  too.
- **Linear equations with several unknowns** wait like any other
  constraint, since another goal will often pin them down. If the search
  runs out of goals with some still waiting, it takes the one with the
  fewest unknowns and binds its last unknown to the rest of it: a variable
  can be bound to an expression, as well as a value. When some of an
  expression's unknowns are solved later, it's brought up to date the next
  time it's looked at. Waiting first matters: eliminating eagerly builds
  expressions with coefficients like 1/2^depth, which overflow 64 bits.
