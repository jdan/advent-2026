# ================================================================
# Advent of Code 2026, Day 2: Fulminating Farmland
# A robot drives along waypoints coloured  r o y g b v r o y g b v ...
# Each letter of the input sends it to the NEXT waypoint of that colour.
# Starting on red, how far does it travel in total?
#
# Run it:  pbpaste | ./build/nl part1.nl
# ================================================================
#
# A crash course in NINELIVES:
#
#   #            starts a comment. Everything after it on the line is ignored.
#   words        are separated by spaces and run left to right. Each one takes
#                its inputs from the stack and leaves its outputs there.
#   3 4 +        pushes 3, pushes 4, then + replaces them with 7.
#   : name ... ; defines a new word. Using the name runs the words inside it.
#   [ ... ]      is a quotation: code pushed as a value, to be run later
#                by words like if and loop.
#
# The stack is exactly NINE slots deep, the cat's nine lives. Pushing a tenth
# value pushes the oldest one off the bottom, and popping from an "empty"
# stack just gives 0. This program never uses more than six slots.
#
# Stack comments look like  ( before -- after ), with the top on the RIGHT.
# For example  ( a b -- b a )  is swap.

# ----------------------------------------------------------------
# dist ( pos target -- d )
#
# How far it is from colour index `pos` to the next waypoint of colour
# index `target`, where r=0 o=1 y=2 g=3 b=4 v=5:
#
#   d = ((target - pos - 1) mod 6) + 1
#
# The "- 1 ... + 1" makes the answer 1..6 rather than 0..5, because asking for
# the colour you're already on still moves you a full lap (6).
# mod always returns a non-negative result here, even for negative inputs.
#
#             stack: pos target
#   swap             target pos
#   -                (target - pos)
#   1 -              (target - pos - 1)
#   6 mod            0..5
#   1 +              1..6

: dist  swap - 1 - 6 mod 1 + ;

# ----------------------------------------------------------------
# step ( total pos char -- total' pos' )
#
# Handle one character of input. `find` looks the character up in the string
# "roygbv" and returns its index, or -1 if it isn't there (e.g. a newline).
#
#   "roygbv" find      total pos target
#   dup 0 <            total pos target is-not-a-colour?
#   [ drop ]           not a colour: throw target away, nothing changes
#   [ ... ] if         a colour: move the robot (below)
#
# Moving the robot:
#
#             stack: total pos target
#   over over        total pos target pos target
#   dist             total pos target d
#   rot              total target d pos       (rot: a b c -- b c a)
#   drop             total target d           (forget the old position)
#   rot              target d total
#   +                target total'
#   swap             total' target            (target is the new position)

: step
  "roygbv" find
  dup 0 < [ drop ] [ over over dist rot drop rot + swap ] if ;

# ----------------------------------------------------------------
# main
#
#   0 0              total = 0, position = 0 (red)
#   [ ... ] loop     run the quotation, then pop a flag: repeat while it's 1
#     getc           push the next input character, or -1 at the end
#     dup 0 <        at the end?
#     [ drop 0 ]     yes: drop the -1, push 0 (stop)
#     [ step 1 ]     no: process it, push 1 (keep going)
#     if
#   drop .           drop the position and print the total
#
# On test.in ("obbvb"), total and position evolve like this:
#
#   char  target  dist  total  pos
#    o      1      1      1     1
#    b      4      3      4     4
#    b      4      6     10     4
#    v      5      1     11     5
#    b      4      5     16     4      → prints 16

0 0
[ getc dup 0 < [ drop 0 ] [ step 1 ] if ] loop
drop .
