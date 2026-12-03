# TreeScript

A small, Lua-flavoured language whose programs are **Game Boy Advance
cartridges**. Written for [Day 3: Foggy Forest](https://adventofcode.com/2026/day/3).

![Watching the search on one of the puzzle's example maps](screenshots/watch.gif)

*B on one of the puzzle's example maps, recorded from mGBA. The yellow frame
is the tree being tried. Rejected squares are pale with red corners, and the two
squares found flash white.*

| Title | B: watch the search | A: solve |
| --- | --- | --- |
| ![The example forest](screenshots/title.png) | ![A square being found](screenshots/watch.png) | ![The answer](screenshots/solved.png) |

The cartridge draws the forest, then:

- **A** solves at full speed and shows the answer, with how long it took.
- **B** animates the search. The yellow frame is the tree being tried as a
  top-left corner. Each candidate square is outlined, with a green or red dot
  on each other corner. A square whose four corners are all trees flashes white.
  **Up/Down** changes the speed (fast speeds skip the drawing), and **Start**
  skips to the end.

A forest too big for the screen is drawn from its top-left corner, as much as
fits. The solving itself is the same few lines either way:

```lua
function count_squares()
  local count = 0
  for r = 1, h - 1 do
    local top = rows[r]
    for c = 1, w - 1 do
      if top[c] == '#' then
        for k = 1, min(h - r, w - c) do
          if top[c + k] == '#' then
            local bottom = rows[r + k]
            if bottom[c] == '#' and bottom[c + k] == '#' then
              count = count + 1
            end
          end
        end
      end
    end
  end
  return count
end
```

## Part 2

Part 2 counts squares at **any rotation**. `part2.tree` is the same
cartridge, A and B included. B now outlines tilted squares too.

![Watching part 2's search find six tilted squares](screenshots/watch2.gif)

*B in `part2.tree`, on the puzzle's example map with six tilted squares.*

Every square is a corner A plus an edge vector `v = (dx, dy)`. The other
corners are `A + v`, `A + v + v'` and `A + v'`, where `v'` is `v` turned a
quarter. A square's four edges are `v` turned 0 to 3 quarters, and exactly one
of those has `dx > 0, dy >= 0`. So counting only those vectors counts every
square once. Part 1's squares are the `dy = 0` ones.

That's a lot more candidates, so A checks 32 corners at once. Each row of the
forest is stored as bits. For a fixed `(dx, dy)`, the corners that work along a
row are

    row r  AND  row r+dy << dx  AND  row r+dx << -dy  AND  row r+dx+dy << dx-dy

(shifted by columns), and `popcount` counts them. On a dense random 150×150
forest that takes about a minute at real GBA speed (the one-at-a-time loop took
over four). Through `run.mjs`, which runs the emulator unthrottled, it's a few
seconds.

The compiler, `treesc`, is the whole toolchain. It parses TreeScript, generates
ARM Thumb machine code for the GBA's ARM7TDMI itself, and writes a `.gba` ROM.
There's no assembler, linker or devkitARM involved. The puzzle input is baked
into the cartridge at build time.

## Building and running

```sh
make                                  # build/treesc (the compiler)
make wasm                             # build/treesc.wasm (~38 KB, no WASI)

./build/treesc part1.tree < test.in   # writes part1.gba (part2.tree likewise)
pbpaste | ./build/treesc part1.tree   # puzzle input from the clipboard
node treesc.mjs part1.tree < test.in  # same, with the wasm compiler

open part1.gba                        # play it in your GBA emulator
```

### The answer in the terminal

The cartridge waits on its title screen for A or B, so to get the answer
without pressing anything, build it with `-D autoplay=1`. That presses A
for you. `run.mjs` then prints the answer and closes the emulator:

```sh
pbpaste | ./build/treesc part1.tree -D autoplay=1 && node run.mjs part1.gba
pbpaste | ./build/treesc part2.tree -D autoplay=1 && node run.mjs part2.gba
```

### Testing without pressing buttons

`run.mjs` launches [mGBA](https://mgba.io/) (`brew install mgba`) and echoes
what the program prints, through mGBA's debug log. It closes the emulator when
the program finishes. Each `screenshot()` the program takes is saved as a PNG
next to the ROM.

It runs mGBA unthrottled (no audio or video sync), which is many times faster
than a real GBA. The cartridge's `millis()` still counts GBA time. Set
`REALTIME=1` to run at normal speed, `MGBA_FLAGS` to pass other mGBA options,
and `TIMEOUT` (seconds, default 120) to change when it gives up.

`part1.tree` and `part2.tree` wait for a button, so tests build them with a compile-time option
that plays it automatically:

```sh
./build/treesc part1.tree -D autoplay=1 < test.in && node run.mjs part1.gba   # like A → 5
./build/treesc part1.tree -D autoplay=2 < test.in && node run.mjs part1.gba   # watch, with screenshots
./build/treesc part1.tree -D autoplay=3 < test.in && node run.mjs part1.gba   # watch, skipped to the end
```

`./record.sh map.txt screenshots/watch.gif` rebuilds the animation above
(`./record.sh map.txt screenshots/watch2.gif part2.tree` for part 2's). It
builds with `-D autoplay=4`, which takes a screenshot at every step of the
search, then joins the frames into a GIF with ffmpeg.

`.gba` files contain your puzzle input, so they're gitignored.

### Real hardware

A real GBA only boots a cartridge whose header contains Nintendo's logo
bitmap. `treesc` leaves that field empty, and emulators don't check it. To run
on a flash cart, patch the header with a standard tool such as
[gbafix](https://github.com/devkitPro/gba-tools): `gbafix part1.gba`.

## The language

TreeScript is Lua with the dynamic parts taken out.

- **Every value is a 32-bit integer.** `true` is 1, `false` and `nil` are 0,
  and **0 is the only false value** (unlike Lua, where 0 is true).
- **Strings and arrays are 1-indexed**, like Lua. `#x` is the length. Reading
  or writing outside `1..#x` stops the program with *index out of range on
  line N*.
- **Character literals** use single quotes and are numbers: `'#'` is 35.
  Strings use double quotes, and indexing a string gives a character code:
  `"abc"[1]` is 97.
- **Integer division is `//`.** `/` is an error, because there are no
  floats. `//` and `%` round down, as in Lua (`-7 // 2` is -4, and `-7 % 2` is 1).
- **Functions are defined at the top level** and called by name. They aren't
  values. Functions can recurse and call functions defined later.
- **There are no tables with keys** and no closures, metatables or varargs.

```lua
-- comments, and --[[ block comments ]]
local a, b = 1, 2            -- locals (block-scoped)
a, b = b, a                  -- multiple assignment
total = 0                    -- assigning an undeclared name makes a global

local xs = {3, 1, 4}         -- an array
xs[2] = xs[1] + #xs

if a > b then print("bigger") elseif a == b then print("same") else print("smaller") end
while a < 100 do a = a * 2 end
repeat a = a - 7 until a < 0
for i = 1, 10 do total = total + i end
for i = 10, 1, -2 do print(i) end      -- the step must be a number literal
for i = 1, 3 do if i == 2 then break end end

function gcd(x, y)
  if y == 0 then return x end
  return gcd(y, x % y)
end
local function sq(x) return x * x end  -- `local function` works too
```

Operators, from lowest to highest precedence (the same as Lua):

| | |
| --- | --- |
| `or` | short-circuit; returns the deciding value |
| `and` | |
| `< > <= >= == ~=` | 1 or 0 (`!=` also works) |
| `\|` | bitwise or |
| `~` | bitwise xor |
| `&` | bitwise and |
| `<< >>` | shifts (`>>` is logical) |
| `+ -` | |
| `* // %` | |
| `not - # ~` | unary: not, negate, length, bitwise not |

### Built-ins

| | |
| --- | --- |
| `input` | the puzzle input, as a string |
| `print(...)` | prints numbers and string literals, separated by spaces |
| `puts(s)` | prints a string variable |
| `lines(s)` | the lines of `s`, without line endings (handles `\r\n`) |
| `sub(s, i, j)` | characters `i..j` of `s`, as a new string |
| `array(n)` / `bytes(n)` | a new array of `n` numbers / `n` bytes, all 0 |
| `min(a, b)` `max(a, b)` `abs(a)` | |
| `popcount(x)` | the number of 1 bits in `x` |
| `panic(msg)` | stop with an error message in red |
| `peek8/16/32(addr)` | read memory |
| `poke8/16/32(addr, v)` | write memory (e.g. `poke16(0x04000000, 0x0403)`) |
| `option("name")` | a compile-time constant, set with `treesc -D name=value` (0 if not set) |

Graphics, input and time:

| | |
| --- | --- |
| `rgb(r, g, b)` | a colour, each part 0..31 |
| `clear(color)` | fill the screen (240×160) |
| `pixel(x, y, color)` `rect(x, y, w, h, color)` `line(x1, y1, x2, y2, color)` | clipped to the screen |
| `text(x, y, "s", color)` `textn(x, y, n, color)` | 8×10-pixel characters; return the x after the text |
| `console(0)` | `print` stops drawing on the screen (it still logs) |
| `wait_frame()` | wait for the next frame (60 a second) and read the buttons |
| `held(KEY_A)` `pressed(KEY_A)` | is it down / did it just go down? Also `KEY_B`, `KEY_START`, `KEY_SELECT`, `KEY_UP`, `KEY_DOWN`, `KEY_LEFT`, `KEY_RIGHT`, `KEY_L`, `KEY_R` |
| `millis()` | milliseconds since the cartridge started |
| `screenshot()` | send the screen to mGBA's log (`run.mjs` saves it as a PNG) |

Only `print`, `peek*`, `poke*`, `option` and `input` live in the compiler. Everything else
is ordinary TreeScript in [`src/prelude.tree`](src/prelude.tree), which is
compiled into every cartridge. That includes the 3×5 font, the text renderer,
the heap and `//`, because the ARM7TDMI has no divide instruction.

## How it works

**Compiling.** One pass of recursive descent builds a syntax tree, then code
generation walks it and emits Thumb instructions:

- Every expression leaves its result in `r0`. Temporaries are pushed on the
  stack.
- The compiler always knows how many words are pushed, so locals and arguments
  are addressed directly off `sp`.
- `r6` always points at the globals. Top-level locals are stored as globals, so
  functions can see them.
- Conditions in `if` and `while` compile straight to compare-and-branch.
- Array indexing is inline and bounds-checked: about a dozen instructions.
- Forward jumps use `BL` (±4 MB, no range fixups). That's safe because every
  function saves `lr` anyway. Loop back-edges use the short branches.

**The cartridge.**

| ROM | |
| --- | --- |
| `0x00` | header (title `TREESCRIPT`), with an ARM branch to the boot code |
| `0xC0` | ARM: jump to the Thumb code by its absolute address |
| `0xCC` | Thumb boot: set the stack, enable the ROM prefetch, copy the program to IWRAM |
| … | the program: entry, main chunk, functions |
| … | data: string literals and the puzzle input, as `[length][1][bytes]` |

The boot code copies the program into the GBA's 32 KB of internal RAM (IWRAM)
and jumps there, because code runs several times faster from IWRAM than from
the cartridge. The generated code only uses relative branches and PC-relative
constants, so it runs unchanged from either place. A program too big for IWRAM
runs from ROM. Globals sit after the code in IWRAM, the stack grows down from
`0x03007F00`, and arrays and strings come from a bump allocator in the 256 KB
of EWRAM. Text is drawn in bitmap mode 3.

**Speed.** On a random 150×150 forest, part 1's A button takes about 3 to 7
seconds at real GBA speed, and part 2's about a minute.
