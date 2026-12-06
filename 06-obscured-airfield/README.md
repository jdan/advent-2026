# Jalltalk (Jordan's Smalltalk)

A language that is **extremely object-oriented**, like Smalltalk: integers,
booleans, `()`, functions, classes and selectors are all objects, and every
operation is a message send. Its syntax is **Standard ML's**. As in
Smalltalk, the only globals are classes: there are no top-level functions or
variables. A program is a set of classes, one of them called `Main`.
Jalltalk makes `Main input`, with the puzzle input, and sends it `#main`.
Written for [Day 6: Obscured Airfield](https://adventofcode.com/2026/day/6).

The lights on the airfield form a square grid, each wired to its neighbours,
and the input lists the wires (`5-7,6,2`: light 5 is wired to 7, 6 and 2).
Find the light in the middle.

A light on the edge of the grid has fewer than four wires. So switch on the
edge, then every light next to a lit one, and so on inwards. The last light
to come on is the middle one ([part1.jal](part1.jal)):

```sml
class Light id =
  val wires = Set ()
  val on = ref false
  method connect: other = (#add: wires other; #add: (#wires other) self)
  method onEdge = #size wires < 4
  method switchOn = on := true
  method isOn = !on
end

class Airfield manual =
  val lights = Dictionary ()
  ...
  method middle =
    let
      fun lastToLight ring =
        (#do: ring #switchOn;
         case #distinct (#reject: (#flatMap: ring #wires) #isOn) of
           [] => ring
         | next => lastToLight next)
      val [middle] = lastToLight (#select: (#values lights) #onEdge)
    in middle end
end

class Main input =
  method main =
    let val airfield = Airfield input in
      #wireUp airfield;
      #displayNl (#id (#middle airfield))
    end
end
```

Part 2 lays the grid out, then turns (and maybe flips) it so that lights 1,
2 and 3 land on given coordinates, and asks where light 2026 lands
([part2.jal](part2.jal)). It starts with `import "part1.jal"` and builds on
part 1's classes:

```sml
import "part1.jal"            (* Light and Airfield. Our Main replaces part 1's. *)

extend Light =
  method isCorner = #size wires = 2
end

class Layout manual : Airfield manual =      (* part 1's Airfield, plus where each light goes *)
  val spots = Dictionary ()
  method layOut = ...
end
```

Starting at a corner and walking along the edge to the next corner gives the
first row. After that, each light in a row has exactly one wire to a light
not yet placed: the one below it.

To orient it, a point is a Gaussian integer x + yi (`class Point`, with
`+ - * conj norm`), and turning, flipping, scaling and moving the grid is
z ↦ a·z + b, or a·conj(z) + b. Lights 1 and 2 give a and b, and light 3
says whether it's flipped. The map is an object that answers `#value:`, so
it's called like a function:

```sml
class Similarity flip g1 g2 p1 p2 =
  val d = #flipped: self g2 - #flipped: self g1
  val n = #norm d
  method flipped: g = if flip then #conj g else g
  method times: g = (p2 - p1) * #conj d * (#flipped: self g - #flipped: self g1) + #scale: p1 n
  method sends: g to: p = #times: self g = #scale: p n
  method value: g = #divBy: (#times: self g) n
end

val [orient] =
  #select: (#collect: [false, true] (fn flip => Similarity flip g1 g2 p1 p2))
           (fn s => #sends:to: s g3 p3)
...
#displayNl (orient (#position: airfield 2026))
```

The coordinates for lights 1, 2 and 3 are in `Main` (`val manual`). The
example's (11,20, 10,22 and 12,20, with light 7 landing at 12,22) are
different, so `part2.jal` gives the real answer only for real input.

## Running it

```sh
make                                 # build/jalltalk
make wasm                            # build/jalltalk.wasm (~75 KB, no WASI)

./build/jalltalk part1.jal < test.in # → 6
pbpaste | ./build/jalltalk part2.jal # the coordinates of light 2026
pbpaste | ./build/jalltalk part1.jal # the puzzle input, from the clipboard
pbpaste | node run.mjs part1.jal     # the same, with the wasm build
```

## Everything is a message

SML's syntax, read as Smalltalk:

| You write | It means |
| --- | --- |
| `#size xs` | send `#size` to `xs` |
| `#at:put: a 1 x` | send `#at:put:` to `a`, with `1` and `x`. A selector takes as many arguments as it has colons. |
| `3 + 4` | send `#+` to `3` with `4`. Every infix operator is a message to its left operand. |
| `7 div 2` | send `#div:` to `7` with `2`. A named operator sends a keyword message. |
| `f x` | send `#value:` to `f` with `x`. Anything that answers `#value:` is a function. |
| `x :: xs` | send `#::` to `x` with `xs` |
| `!r`, `r := x` | send `#value` to `r`, and `#:=` with `x` |
| `~x` | send `#negated` to `x` |
| `Light 7` | send `#value:` to the class `Light`, which makes a new `Light`. A class is the function that constructs it, like an SML constructor. |
| `#id light` | read `light`'s field `id`. Every field gets a reader method, so this looks like SML's `#id record`. |
| `case l of [] => a \| x :: rest => b` | ask `l` `#isEmpty`, then `#head` and `#tail`. So any object that answers those three messages can be matched as a list. |
| `val (a, b) = t` | ask `t` `#at: 1` and `#at: 2` |
| `case s of Square side => ...` | ask whether `s` is a kind of `Square`, then read its field |
| `if c then a else b` | test for `true` and `false`, and send anything else `#mustBeBoolean` (as Smalltalk-80 does), then test the answer |

Selectors are objects too, so they can be passed anywhere a function goes:
`#collect: lights #id`, `#inject:into: xs 0 #+`, `#do: ring #switchOn`. A
selector given fewer arguments than it needs waits for the rest:
`#do: xs (#add: set)`. Functions are curried: `f 1 2 3`, `(f 1) 2 3` and
`((f 1) 2) 3` are all the same call.

### Classes

```sml
class Shape name =
  method describe = name ^ " with area " ^ #asString (#area self)
end

class Rect w h : Shape "rect" =          (* Rect inherits from Shape *)
  method area = w * h
end

class Square s : Rect s s =
  val diagonalSquared = 2 * s * s         (* a field, computed when made *)
  method describe = "square! " ^ #describe super
end

extend Int =                              (* classes are open, even Int *)
  method squared = self * self
end
```

`class Name params : Super args = ... end`: the parameters become fields,
and so do the `val`s. Fields are immutable, as values are in SML, so mutable
state goes in a `ref`. Every class inherits from `Object`.

A `val` or `fun` at the top level is an error. Inside a method, `let val`
and `let fun` are local, as in SML. Printing is a message too:
`#displayNl x` shows `x` and a newline (a String without quotes), and
`#printNl x` shows `#printString x`. Errors are raised as in Smalltalk:
`#error: self "message"`.

### Unsafe on purpose

- **`doesNotUnderstand:`.** A message an object has no method for is turned
  into a `Message` (`#selector msg`, `#arguments msg`) and sent to the object
  as `#doesNotUnderstand:`. Overriding it makes proxies:

  ```sml
  class Counting target =
    val sent = ref 0
    method doesNotUnderstand: msg = (sent := !sent + 1; #sendTo: msg target)
  end
  ```

- **`#perform:withArguments:`** sends a selector that's only known at run
  time.
- **Open classes.** `extend` adds methods to any class, including `Int`,
  `String`, `Object` and `True`. An `extend Object` method is understood by
  everything.
- **User-defined truthiness.** `if` asks a non-Boolean for `#mustBeBoolean`:
  `class Maybe x = method mustBeBoolean = #not (#isUnit x) end`.
- **`infix 6 +++`** makes a new operator, and `method +++ n = ...` defines it.

## The language

**Expressions:** integers (`~5` is negative), `"strings"` (with `\n`, `\t`,
`\"`, `\\`), characters `#"a"`, `true`, `false`, `()`, lists `[1, 2]`,
tuples `(1, "a")` (which are Arrays), `fn pat => e | pat => e`,
`let val/fun ... in e; e end`, `(e; e)`, `if`, `case e of pat => e | ...`,
`while e do e`, `andalso`, `orelse`, `self`, `super`, comments `(* ... *)`.

**Top level:** `class`, `extend`, `infix n op`, `infixr n op`, and
`import "file.jal"`, which loads another file's classes (once; the path is
relative to the importing file). A class declared again replaces the earlier
one, which is how a program's `Main` replaces the `Main` of a file it
imports. **In a
`let`:** `val pat = e`, `fun f pat ... = e | f pat ... = e`. `ref x` makes a
`Ref` (it's syntax for the class `Ref`, not a function).

**Patterns:** names, `_`, literals, `()`, `[]`, `[a, b]`, `x :: xs`,
`(a, b)`, and class constructors `Light id` (parenthesised as a function
parameter).

**Operators** (SML's precedences): `* / div mod`, `+ - ^`, `:: @` (right),
`= <> < > <= >= ==`, `:= o`. `==` is identity; `=` is equality, which each
class defines.

**The library** ([src/prelude.jal](src/prelude.jal), written in Jalltalk):

| Class | Messages |
| --- | --- |
| everything | `= <> == class hash isKindOf: respondsTo: perform:withArguments: printString asString display displayNl printNl error: o: isUnit` |
| `Int` | `+ - * div: mod: quot: rem: < > <= >= abs max: min: isEven isOdd negated asCharacter printString: (radix) to: timesRepeat:` |
| `Char` | `asInteger isDigit digitValue isVowel < <= > >=` |
| `Boolean` | `not ifTrue:ifFalse: and: or:` |
| `String` | `size at: ^ copyFrom:to: split: lines asInteger asInteger: (radix) asSymbol`, plus `Collection` |
| `Collection` (`List`, `Array`, `String`, `Set`, `Dictionary`) | `do: collect: select: reject: flatMap: inject:into: detect: anySatisfy: allSatisfy: includes: count: size isEmpty sum max min first asList asSet distinct` |
| `List` (`Nil`, `Cons`) | `head tail reverse @ at: take: drop: join: sort sort:` |
| `Array` | `Array n` makes one of size n. `at: at:put: fill:` |
| `Dictionary` | `Dictionary ()`. `at: at:put: at:ifAbsent: at:ifAbsentPut: includesKey: removeKey: keys values keysAndValuesDo:` |
| `Set` | `Set ()`. `add: remove: includes:` |
| `Ref` | `ref x` (or `Ref x`). `!r`, `r := x` |

Errors name the file and line: `part1.jal:12: error: a Light does not
understand #frob`. A failed `val` or `case` match is an error too.

## How it works

`src/jalltalk.c` is freestanding C with no libc, with a native host
(`src/main.c`) and a wasm host (`src/wasm.c`, run by `run.mjs`). The prelude
is embedded with `xxd -i`.

- **Each class is compiled to bytecode when it's declared**, so it exists,
  and its constructor patterns can be used, from the next declaration on.
  After the last one, Jalltalk makes `Main` and sends it `#main`.
- **A stack machine with no C recursion.** Sends and calls push frames on an
  explicit stack, and a send or call in tail position reuses the caller's
  frame, so loops written as recursion run in constant space.
  `deep 200000` (non-tail recursion) works in wasm too.
- **Calling is one operation for everything.** A block, a selector, a class
  or a partial application is applied to however many arguments it's given.
  With too few it becomes a partial application, and with too many the rest
  are applied to the result.
- **Closures copy what they capture**, which is safe because values are
  immutable. Local `fun`s refer to themselves directly, and top-level ones
  through their global, so they can call each other.
- **Method lookup** walks the superclass chain through a global method
  cache. A class's name is its only global. Integers and characters are tagged immediates, so arithmetic
  doesn't allocate. Everything else comes from a bump arena that is never
  freed.
