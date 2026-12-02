# ================================================================
# Advent of Code 2026, Day 2: Fulminating Farmland, Part Two
# Rearrange the program so that every move goes as far as possible:
# at each step, use whichever remaining colour moves the robot furthest.
#
# Run it:  pbpaste | ./build/nl part2.nl
#
# New to NINELIVES? Read part1.nl first. It explains the syntax.
# ================================================================
#
# We don't need to simulate the rearranging. Here's why.
#
# The furthest possible move is 6: a full lap back to the colour you're
# already on. So the robot always uses up EVERY instruction of its current
# colour first. When that colour runs out, the next best is the colour one
# step BEHIND it (distance 5), then two behind (4), and so on.
#
# So, starting on red, the robot sweeps backwards through the colours exactly
# once, skipping any it has no instructions for:
#
#     r  →  v  →  b  →  g  →  y  →  o
#     0     1     2     3     4     5      ← "steps back" from red
#
# Every move costs 6, except the first move into each new colour, which costs
# 6 minus however many steps back that colour is from the previous one. Those
# shortfalls add up to the steps-back of the LAST colour reached, which is
# just the largest steps-back of any colour in the program. So:
#
#     total = 6 × (number of instructions) − (largest steps-back)
#
# Example: rybryb → rrbbyy. It has 6 instructions, and the colours it uses
# are r (0), b (2) and y (4), so the largest steps-back is 4.
#     6 × 6 − 4 = 32  ✓   (the moves are 6 6 4 6 4 6)
#
# This only needs two slots of the stack: a count and a maximum.

# ----------------------------------------------------------------
# max ( a b -- larger )
#
#   over over <        a b (a<b?)
#   [ swap ] [ ] if    if a<b, swap so the larger one is underneath
#   drop               drop the smaller one

: max  over over < [ swap ] [ ] if drop ;

# ----------------------------------------------------------------
# back ( index -- steps )
#
# How many steps back from red a colour index is:
#   r=0 → 0,  o=1 → 5,  y=2 → 4,  g=3 → 3,  b=4 → 2,  v=5 → 1
#
#   6 swap -     6 - index
#   6 mod        turns red's 6 into 0

: back  6 swap - 6 mod ;

# ----------------------------------------------------------------
# step ( n far char -- n' far' )
#
# n counts the instructions so far, and far is the largest steps-back so far.
#
#             stack: n far char
#   "roygbv" find    n far index      (-1 if not a colour)
#   dup 0 <          not a colour?
#   [ drop ]         ignore it
#   [ back           n far steps
#     max            n far'
#     swap 1 +       far' n'
#     swap ]         n' far'
#   if

: step
  "roygbv" find
  dup 0 < [ drop ] [ back max swap 1 + swap ] if ;

# ----------------------------------------------------------------
# main
#
#   0 0                     n = 0, far = 0
#   [ ... ] loop            read every character, same loop as part 1
#   swap 6 * swap -         6 × n − far
#   .

0 0
[ getc dup 0 < [ drop 0 ] [ step 1 ] if ] loop
swap 6 * swap - .
