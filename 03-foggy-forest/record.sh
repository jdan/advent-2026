#!/bin/sh
# Record the B-button animation of a solution as a GIF, from frames rendered
# by mGBA:   ./record.sh map.txt screenshots/watch.gif [part1.tree]
#
# Builds the cartridge with -D autoplay=4 (a screenshot at every step of the
# search), runs it with run.mjs, then has ffmpeg join the frames: the title
# and the final count are held, and so are steps that find a square (they
# have a white outline in the forest area).
set -e
map=${1:?usage: ./record.sh map.txt out.gif [program.tree]}
out=${2:?usage: ./record.sh map.txt out.gif [program.tree]}
prog=${3:-part1.tree}
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

./build/treesc "$prog" -o "$dir/rec.gba" -D autoplay=4 < "$map"
TIMEOUT=900 node run.mjs "$dir/rec.gba" 2>/dev/null

python3 -I - "$dir" <<'PY'
import sys, zlib, struct, glob, re
d = sys.argv[1]
files = sorted(glob.glob(d + "/rec-shot*.png"), key=lambda p: int(re.search(r"shot(\d+)", p).group(1)))
def found(path):
    b = open(path, "rb").read(); i = 8; idat = b""
    while i < len(b):
        n, t = struct.unpack(">I4s", b[i:i+8]); data = b[i+8:i+8+n]; i += 12 + n
        if t == b"IHDR": w = struct.unpack(">I", data[:4])[0]
        if t == b"IDAT": idat += data
    raw = zlib.decompress(idat); stride = w * 3 + 1
    return any(b"\xff\xff\xff" in raw[y * stride + 1:(y + 1) * stride] for y in range(264))
out = []
for k, f in enumerate(files):
    dur = 1.5 if k == 0 else 3.0 if k == len(files) - 1 else 1.2 if found(f) else 0.35
    out.append(f"file '{f}'\nduration {dur}")
out.append(f"file '{files[-1]}'")
open(d + "/list.txt", "w").write("\n".join(out) + "\n")
PY

ffmpeg -loglevel error -y -f concat -safe 0 -i "$dir/list.txt" \
  -vf "split[a][b];[a]palettegen=max_colors=32[p];[b][p]paletteuse=dither=none" \
  -loop 0 "$out"
echo "wrote $out"
