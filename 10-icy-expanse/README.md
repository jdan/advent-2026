# JOOP (Jordan's OOP)

**Ruby's syntax**, with the parts of the object-oriented canon that Ruby
leaves out: abstract classes, interfaces, `final`, typed signatures, checks
that run before the program does, and **class diagrams**. Written for
[Day 10: Icy Expanse](https://adventofcode.com/2026/day/10).

Each region of a frozen lake is a maze with robots (`@`) and shelters (`S`).
Get every robot into a shelter of its own in the fewest instructions, and
multiply the regions' totals together.

Robots can't share a tile, but they never have to walk around each other: if
one is parked in the way, the two can swap shelters for free. So a region's
total is the cheapest pairing of robots with shelters, by walking distance.
[part1.joop](part1.joop) says so with seventeen classes:

```ruby
abstract class Tile
  @exits : Hash(Direction, Tile) = {}

  def self.from(glyph : String) : Tile            # a static factory...
    case glyph
    when Crystal::GLYPH then Crystal.new
    when Shelter::GLYPH then Shelter.new
    when Path::GLYPH, Robot::GLYPH then Path.new
    else raise UnknownGlyphError.new(glyph)
    end
  end

  abstract def walkable? : Boolean

  private def initialize                          # ...which is the only way to make a tile
  end
end

abstract class Dispatcher
  def initialize(@navigator : Navigator)
  end

  final def fewest_instructions(region : Region) : Integer
    plan(region) || raise(StrandedRobotError.new(region))
  end

  protected abstract def plan(region : Region) : Integer?
end
```

This is its class diagram, drawn by `./build/joop --diagram=svg part1.joop`:

![The classes of part1.joop](part1.svg)

In part 2 every instruction goes to all of a region's robots at once, and
each one follows it if it can. [part2.joop](part2.joop) uses all of part 1's
classes, and its main program differs from part 1's by one word:

```ruby
require_relative "part1"
...
regions = Region.parse_all(STDIN.read)
dispatcher = BroadcastDispatcher.new(BreadthFirstNavigator.new)     # was PairingDispatcher
puts HarvestReport.new(regions, dispatcher).answer
```

A robot is a state machine: its states are tiles, and instructions move it
between them. Robots in separate mazes only have the instructions in common,
so the question is which is the shortest list of instructions that settles
every machine at once. `Machine` is an abstract class that finds all of a
machine's states, and it has two subclasses: a `Crew` is the robots in one
maze, and a `Pair` is two other machines following the same instructions.

```ruby
class Pair < Machine
  def initialize(@left : Machine, @right : Machine)
  ...
  protected

  def start = [0, 0]
  def safe?(states) : Boolean = @left.settled?(states[0]) && @right.settled?(states[1])

  def follow(states, direction : Direction, number : Integer)
    [@left.moves(states[0])[number], @right.moves(states[1])[number]]
  end
end
```

`BroadcastSearch` is an A* search over all the machines' combined states.
Settling all of them takes at least as long as settling any two, and pairs
are small enough to solve completely first, so the slowest pair is the
estimate of what's left. ([Its class diagram](part2.svg) has 27 classes.)

## Running it

```sh
make                                    # build/joop
make wasm                               # build/joop.wasm (~160 KB, no WASI)

./build/joop part1.joop < test.in       # → 48384
./build/joop part2.joop < test.in       # → 11424
pbpaste | ./build/joop part1.joop       # the puzzle input, from the clipboard
pbpaste | node run.mjs part1.joop       # the same, with the wasm build

./build/joop --diagram part1.joop       # the class diagram, in the terminal
./build/joop --diagram=svg part1.joop > part1.svg
```

`run.mjs` takes `--diagram` too.

## Class diagrams

`--diagram` reads a program without running it and draws its classes in UML:

```
 ┌───────────────────────┐    ┌─────────────┐
 │      «interface»      │    │ «interface» │
 │      Describable      │    │ Comparable  │
 ├───────────────────────┤    └─────────────┘
 │ + describe() : String │           △
 └───────────────────────┘           ┆
             △                       ┆
             ┆                       ┆
             ┆                       ┆
          ┌──┴───────────────────────┴──┐
          │         «abstract»          │
          │           Animal            │
          ├─────────────────────────────┤
          │ # count : Integer           │
          │ + name : String             │
          ├─────────────────────────────┤
          │ + initialize(name : String) │
          │ + noise() : String          │
          └─────────────────────────────┘
                         △
                         │
              ┌──────────┴─────────┐
              │        Dog         │
              ├────────────────────┤
              │ + noise() : String │
              └────────────────────┘
```

| In the diagram | In the program |
| --- | --- |
| solid line, hollow triangle | `class Dog < Animal` |
| dashed line, hollow triangle | `implements Describable` |
| solid arrow, labelled `robots *` | a field: `@robots : Array(Robot)`. `*` is many, and `0..1` is a `Robot?` |
| dashed arrow | the class mentions the other one, in a signature or in its code |
| `+` `#` `-` | public, protected, private. A field is `+` if it has a public `attr_reader`, and otherwise `#`, because subclasses can use it. |
| *italic* / underlined (SVG) | abstract / static |
| grey box (SVG) | a class from the standard library |

A signature over 48 characters wide loses its parameter names. A program can
draw itself: `puts ClassDiagram.text`, or `ClassDiagram.svg`.

## The language

### Classes

```ruby
interface Describable
  abstract def describe : String
  def introduce = puts(describe)          # interfaces can have default methods
end

abstract class Animal implements Describable, Comparable
  LEGS = 4                                # a constant: Animal::LEGS
  @@count : Integer = 0                   # a static field, shared with subclasses
  @tricks : Array(String) = []            # a field, with its starting value
  attr_reader :name

  def initialize(@name : String)          # declares, checks and sets @name
    @@count += 1
  end

  def self.count : Integer = @@count      # a static method, in one line
  abstract def noise : String
  def describe : String = "#{@name} says #{noise}"
  def <=>(other) = name <=> other.name    # gives < <= > >= clamp, from Comparable

  private

  def secret = "only without a receiver, or on self"
end

final class Dog < Animal
  def noise : String = "woof"
end
```

- **Fields have to be declared**, with a type or a starting value, or as a
  constructor's `@name` parameter. Nothing outside the object and its
  subclasses' methods can see one without an `attr_reader`, `attr_writer` or
  `attr_accessor`.
- **`public`, `protected` and `private`** go before one method, or on a line
  of their own for the rest of the class. They mean what they do in Ruby, and
  they also work on static methods. A `private def initialize` means only the
  class itself (and its subclasses) can call `new`.
- **`super`** alone passes on the method's own arguments.
- **Methods belong to classes.** A `def` at the top level is an error, and
  classes can't be reopened. The top level is for the main program.
- **Types** are optional: `Integer`, `Tile?` (or nil), `Integer | String`,
  `Array(Tile)`, `Hash(Tile, Integer)`, `Any`, `Self`, and `Void` for a method
  that answers nil. Arguments, results and fields are checked when they're
  set. The types inside `Array(...)` aren't checked: they're for the reader
  and the diagram.

### Checked before it runs

```
part1.joop:9: B must define area, which is abstract in Shape
part1.joop:9: Shape is abstract, so it can't be instantiated
part1.joop:9: Shape#name is final, so it can't be overridden in Square
part1.joop:9: B#f can't be less visible than the one it overrides, which is public
part1.joop:9: B#f must accept the same arguments as the one it overrides, in A
part1.joop:9: A has no variable or method blah
part1.joop:9: A has no field @x (declare it: @name : Type)
part1.joop:9: A's constructor is private
```

Calls on `self` and on a class named in the code are checked, with their
number of arguments. Calls on other objects are looked up when they run.

### The rest is Ruby

Blocks (`{ |x| ... }`, `do |x| ... end`, `yield`, `&block`, `&:name`), with
`break`, `next` and `return` working as they do in Ruby; lambdas
(`->(x) { x + 1 }`, called with `.call(1)` or `.(1)`);
`if/elsif/else`, `unless`, `while`, `until`, `case/when` (through `===`),
all usable as values, and `... if x` after a statement; `begin/rescue/else`
and `raise`; string interpolation; `a, b = b, a`; `||=`, `+=`; `&.`;
symbols, ranges, arrays and hashes; operator methods (`def +(other)`,
`def [](i)`); calls without parentheses; `require_relative`; and
`if __FILE__ == $0`, so that another file can use a program's classes.

What's different: strings are immutable and measured in bytes, integers have
63 bits (and overflow is an error), and there are no floats, regexes,
keyword arguments, modules (use interfaces), `ensure` or `method_missing`.

**The library** ([src/prelude.joop](src/prelude.joop), written in JOOP):
`Object`, `Class`, `Integer`, `String`, `Symbol`, `Boolean`, `Array`, `Hash`
(keeps insertion order), `Set`, `Range`, `Proc`, the interfaces `Enumerable`
(write `each`, get `map select reduce sum min_by sort_by group_by
each_slice` ...) and `Comparable`, Ruby's exceptions, `STDIN.read`, and
`ClassDiagram`.

An uncaught exception shows where it came from:

```
part1.joop:41: there's no tile that looks like "x" (UnknownGlyphError)
  at part1.joop:41 in Tile.from
  at part1.joop:121 in a block in Region#lay_row
  ...
```

## How it works

`src/joop.c` is freestanding C with no libc, with a native host
(`src/main.c`) and a wasm host (`src/wasm.c`, run by `run.mjs`). The prelude
is embedded with `xxd -i`.

- **Parse, link, compile, run.** The whole program is parsed first, so
  classes can come in any order. Linking lays out each class's fields, builds
  its method table and makes the checks above. Then each method is compiled
  to bytecode.
- **A stack machine with no C recursion**, so recursion 200,000 calls deep
  works in wasm too. `return` and `break` from a block unwind the explicit
  frame stack.
- **Call sites remember** the last class they saw and the method it had.
  Visibility is checked when a site looks a method up, not on every call.
- **Blocks share variables.** Only the variables a block uses are moved to
  the heap.
- **A mark-and-sweep collector**, with free lists by size. It only runs
  between instructions, so primitives can hold objects in C variables.
- **The diagram** (`src/diagram.c`) is a layered layout: superclasses go above
  subclasses and owners above what they own, each layer is reordered to
  reduce crossings, boxes settle near their neighbours, and lines run in
  channels between the layers. It's laid out in character cells, so the
  terminal and the SVG get the same picture.
