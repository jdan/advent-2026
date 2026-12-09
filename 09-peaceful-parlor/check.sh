#!/bin/sh
# Check that a solution's terse comment (the lines after "⍝ Terse:") is
# what `jot --terse` makes of it, and that it gives the same answer.
#   ./check.sh part1.jot [input]
set -e
prog=$1; input=${2:-test.in}
dir=$(mktemp -d); trap 'rm -rf "$dir"' EXIT
sed -n '/^⍝ Terse:$/,$p' "$prog" | tail -n +2 | sed 's/^⍝ //' > "$dir/comment.jot"
./build/jot --terse "$prog" > "$dir/terse.jot"
if ! cmp -s "$dir/comment.jot" "$dir/terse.jot"; then
  echo "$prog: the terse comment is out of date. It should be:"; sed 's/^/⍝ /' "$dir/terse.jot"; exit 1
fi
long=$(./build/jot "$prog" < "$input"); short=$(./build/jot "$dir/terse.jot" < "$input")
if [ "$long" != "$short" ]; then echo "$prog: the terse version prints $short, not $long"; exit 1; fi
echo "$prog: ok ($long)"
