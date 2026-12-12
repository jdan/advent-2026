# Luaj

Lua's syntax, compiled for the BEAM, Erlang's virtual machine. Written for
[Day 12: Unfathomable Workshop](https://adventofcode.com/2026/day/12).

```lua
-- one counter process, and a main process that talks to it
function counter(count)
  receive
    when {:add, n} then return counter(count + n)
    when {:get, from} then send(from, {:count, count}) return counter(count)
  end
end

local pid = spawn(function() counter(0) end)
for i = 1, 10 do send(pid, {:add, i}) end
send(pid, {:get, self()})
receive
  when {:count, n} then print("total", n)     -- total  55
end
```

It reads like Lua, but it runs like Erlang: **values never change**, processes
share nothing and talk by sending messages, integers have no limit, and a loop
is a function calling itself.

## Building and running

Luaj needs Erlang/OTP (`brew install erlang`) for `erlc` and `erl`.

```sh
make                          # build/luajc, the compiler, and build/luaj.beam, the runtime
make wasm                     # build/luajc.wasm (freestanding, no WASI)

./luaj part1.luaj < test.in   # → 19472200
./luaj part1.luaj < puzzle-input.in

LUAJC="node run.mjs" ./luaj part1.luaj < test.in   # compile with the wasm build
```

`./luaj` compiles a program and runs it. The compiler, `luajc`, is
freestanding C, built like the other days', and it writes
[Core Erlang](https://www.erlang.org/blog/core-erlang-by-example/): the small
functional language that Erlang, Elixir and LFE are lowered to before BEAM
bytecode. `erlc` turns that into a `.beam` file, and `erl` runs it with the
runtime, [`src/luaj.erl`](src/luaj.erl).

Core Erlang has no assignment and no loops, so the compiler does what the BEAM
needs:

- **Assigning to a local binds a new variable.** The compiler keeps track of
  which one holds the local now.
- **The code after an `if`, a loop or a `receive` becomes a function**, which
  each branch calls with the locals it may have changed.
- **A loop is a function that calls itself**, and `break` calls the code after
  it.

So every statement ends in a tail call, and a `return` in the middle of a loop
is simply the value of that branch.

## Part 1

The map is room T expanded eight times, and then built. With 19×19 rooms that's
19^10 cells on a side, about six trillion, so it can't be searched. But each
built room has one door in the middle of each wall, so all that matters about a
room is how far each of its doors is from the others: a 4×4 table.

A room expanded once is a square of built rooms, with a door on its edge for
each room along it. The schematic is made so that only the middle ones lead
anywhere; the rest are dead ends. So an expanded room is again a room with four
doors, and its table comes from a small Dijkstra over the tables of the rooms
inside it. [`part1.luaj`](part1.luaj) does that one level at a time, up to the
whole workshop, with **one process per kind of room** at each level. Each one
works out its room's table from the level below, and checks the property as it
goes: if an off-centre door ever leads out, it stops with an error rather than
give a wrong answer.

It takes half a second. Following pipes between junctions, as the first
version did, was fine for the example, but the real input has about 10^22
junctions.

## What's different from Lua

**Values never change.** `t[k] = v` and `t.x = v` make a new table and store it
in the local `t`. Anything else holding the old table still has it:

```lua
local t = {1, 2, 3}
local u = t
u[1] = 100
print(t[1], u[1])        -- 1  100
```

So a function can't change its caller's tables or locals: it returns new ones
instead. Assigning to a local of an enclosing function is an error, because
closures capture values, not variables.

**Tables are Erlang maps.** Arrays are tables with the keys 1 to n. `t.x` is
`t[:x]`, with the **atom** `:x` as the key, not the string `"x"`:

```lua
local point = {x = 1, y = 2}
print(point.x, point["x"])       -- 1  nil
```

Strings are Erlang binaries, `nil`, `true` and `false` are atoms, and `:ok` is
the atom `ok`. Integers are exact at any size (`2 ^ 100` is
1267650600228229401496703205376), `/` divides to a float, and `//` rounds down.
`#` is Lua's length: the n where `t[n]` is set and `t[n + 1]` isn't.

**`a:f(...)` means two things.** If `a` is a local, it's a method call, as in
Lua: `line:sub(1, 3)` is `sub(line, 1, 3)`. Otherwise `a` is an Erlang module:
`lists:seq(1, 5)` and `erlang:system_info(:schedulers_online)` call Erlang
directly.

Some methods store their result back. As a statement, `t:insert(x)` is
`t = t:insert(x)`, and `t:sort()` is `t = t:sort()`.

**Functions return one value.** `return a, b` returns the table `{a, b}`, and
`local a, b = f()` takes it apart again.

**Top-level functions belong to the module**, and other files can call them as
`part1:parse(text)`. The rest of the file's top level is its `main`. A function
can't see the file's top-level locals.

## Processes

| | |
| --- | --- |
| `spawn(f)` | runs the function `f` in a new process (linked: if it crashes, so does the program) |
| `send(pid, msg)` | puts a message in the process's mailbox |
| `self()` | the current process |
| `receive ... end` | takes the first message that matches a `when`, waiting for one if needed |
| `cores()` | how many schedulers the BEAM is running: one per core |

```lua
receive
  when {:result, n} if n > 0 then print("got", n)
  when {:stop} then return
  after 1000 then print("nothing for a second")
end
```

`match value when pattern then ... else ... end` takes apart a value in the same
way. A pattern is `_`, a name (which binds), a literal (`3`, `"text"`, `:atom`,
`nil`), an array `{a, b}` (exactly two items), or `{x = p}` (has the key `x`,
matching `p`). After a pattern, `if` adds a test, which can compare, do
arithmetic, and call `erlang:is_integer(x)` and the like.

## Built-in functions

| | |
| --- | --- |
| Output and input | `print(...)` `write(...)` `format(fmt, ...)` (`%d %s %f %x` with widths) `input()` (all of stdin) |
| Values | `tostring` `tonumber` `type` `error(msg)` `assert(v, msg)` |
| Strings | `lines` `split(s, sep)` `sub(s, i, j)` `chars` `trim` `find` `upper` `lower` `byte(s, i)` `char(n)` `rep` `startswith` |
| Arrays | `insert(t, v)` `sort(t, less)` `reverse` `concat(t, sep)` `contains` `sum` `map(t, f)` `filter(t, f)` `range(a, b)` `keys` `values` |
| Loops | `for k, v in pairs(t)` (keys in order) `for i, v in ipairs(t)` `for x in list` (an Erlang list) |
| Maths | `max` `min` `abs` `floor` `ceil` `sqrt` |
| Shared cache | `cache()` (an ETS table) `cached(c, key)` `remember(c, key, value)` (returns `value`) |
| Priority queue | `heap()` `push(h, priority, v)` (a new heap) `pop(h)` (`{priority, v, rest}`, or `nil` if empty) |
| Other | `sleep(ms)` `now()` (milliseconds) `tolist(t)` `fromlist(l)` |

Runtime errors name the line of the program, as in
`error: part1.luaj:104: indexing nil with template`.
