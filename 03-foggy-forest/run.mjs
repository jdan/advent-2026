// Run a TreeScript cartridge in mGBA and echo what it prints:
//   node run.mjs part1.gba
//
// The cartridge sends each printed line to mGBA's debug log, which mGBA
// writes to stdout. The emulator window closes once the program finishes
// (interactive programs that never finish: close the window, or Ctrl-C).
// Each screenshot() the program takes is saved as part1-shot1.png, ...
import { spawn } from "node:child_process";
import { existsSync, writeFileSync } from "node:fs";
import { deflateSync, crc32 } from "node:zlib";

const MGBA = process.env.MGBA ?? "/opt/homebrew/opt/mgba/bin/mgba";
const rom = process.argv[2];
const timeout = Number(process.env.TIMEOUT ?? 120) * 1000;
if (!rom) { console.error("usage: node run.mjs program.gba"); process.exit(2); }
if (!existsSync(rom)) { console.error(`run.mjs: no such file: ${rom}`); process.exit(2); }

// Run unthrottled (no audio/video sync): many times faster than a real GBA.
// The cartridge's own clock (millis) still counts GBA time. REALTIME=1 runs
// at normal speed; MGBA_FLAGS adds any other mGBA options.
const fast = process.env.REALTIME ? [] : ["-C", "audioSync=0", "-C", "videoSync=0"];
const extra = [...fast, ...(process.env.MGBA_FLAGS ?? "").split(/\s+/).filter(Boolean)];
const emu = spawn(MGBA, ["-C", "logToStdout=1", "-l", "24", ...extra, rom], { stdio: ["ignore", "pipe", "inherit"] });
const timer = setTimeout(() => {
  console.error(`run.mjs: no result after ${timeout / 1000}s.`);
  console.error("Is the cartridge waiting for a button? Build it with -D autoplay=1 to press A automatically.");
  finish(1);
}, timeout);
function finish(code) { clearTimeout(timer); emu.kill(); process.exitCode = code; }

// A screenshot arrives as 640 lines of "P" + 60 pixels in hex (BGR555).
let shot = null, shots = 0;
function savePNG(hex) {
  const W = 240, H = 160, S = 2;
  const raw = Buffer.alloc((W * S * 3 + 1) * H * S);
  let o = 0;
  for (let y = 0; y < H * S; y++) {
    raw[o++] = 0;  // filter: none
    for (let x = 0; x < W * S; x++) {
      const i = ((y / S | 0) * W + (x / S | 0)) * 4;
      const v = parseInt(hex.slice(i, i + 4), 16);
      raw[o++] = (v & 31) * 255 / 31; raw[o++] = (v >> 5 & 31) * 255 / 31; raw[o++] = (v >> 10 & 31) * 255 / 31;
    }
  }
  const chunk = (type, data) => {
    const b = Buffer.alloc(12 + data.length);
    b.writeUInt32BE(data.length, 0); b.write(type, 4); data.copy(b, 8);
    b.writeUInt32BE(crc32(b.subarray(4, 8 + data.length)), 8 + data.length);
    return b;
  };
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(W * S, 0); ihdr.writeUInt32BE(H * S, 4); ihdr[8] = 8; ihdr[9] = 2;
  const png = Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]),
    chunk("IHDR", ihdr), chunk("IDAT", deflateSync(raw)), chunk("IEND", Buffer.alloc(0))]);
  const path = rom.replace(/\.gba$/, "") + `-shot${++shots}.png`;
  writeFileSync(path, png);
  console.error(`run.mjs: saved ${path}`);
}

let buf = "";
emu.stdout.on("data", (chunk) => {
  buf += chunk;
  let nl;
  while ((nl = buf.indexOf("\n")) >= 0) {
    const line = buf.slice(0, nl); buf = buf.slice(nl + 1);
    const m = line.match(/^\[(INFO|DEBUG)\] GBA Debug: (.*)$/);
    if (!m) continue;
    const [, level, msg] = m;
    if (level === "INFO") { console.log(msg); continue; }
    if (msg === "treescript:done") return finish(0);
    if (msg === "treescript:shot") shot = [];
    else if (msg === "treescript:shot-end" && shot) { savePNG(shot.join("")); shot = null; }
    else if (shot && msg.startsWith("P")) shot.push(msg.slice(1));
  }
});
emu.on("exit", () => clearTimeout(timer));
