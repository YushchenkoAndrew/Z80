#!/usr/bin/env python3
"""@SCAN_CODE_ASCII test of YOUR lib/KEYBOARD.z80:  python3 tests/scancode.py /path/to/assets [--asm ASSEMBLER]

Runs every scan code 0..255 under 24 modifier states (Ctrl, left Shift, right Shift, Caps Lock up / locked / locked and held down; Ctrl+Shift = letters with bit 7)
and compares the char with a model of PS/2 scan code set 2 that is independent of the tables in the file."""
import os, re, subprocess, sys, shutil, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN = os.path.join(ROOT, "tools", "z80run")

# scan code -> (lower, upper, ctrl) for the keys the library maps
ROWS = [("`1234567890-=", "~!@#$%^&*()_+", [0x0E, 0x16, 0x1E, 0x26, 0x25, 0x2E, 0x36, 0x3D, 0x3E, 0x46, 0x45, 0x4E, 0x55]),
        ("qwertyuiop[]\\", "QWERTYUIOP{}|", [0x15, 0x1D, 0x24, 0x2D, 0x2C, 0x35, 0x3C, 0x43, 0x44, 0x4D, 0x54, 0x5B, 0x5D]),
        ("asdfghjkl;", "ASDFGHJKL:", [0x1C, 0x1B, 0x23, 0x2B, 0x34, 0x33, 0x3B, 0x42, 0x4B, 0x4C]),
        ("zxcvbnm,./", "ZXCVBNM<>?", [0x1A, 0x22, 0x21, 0x2A, 0x32, 0x31, 0x3A, 0x41, 0x49, 0x4A])]
KEYS = {}
for lo, up, codes in ROWS:
    for l, u, c in zip(lo, up, codes): KEYS[c] = (ord(l), ord(u))
KEYS[0x29] = (0x20, 0x20); KEYS[0x0D] = (0x09, 0x09); KEYS[0x52] = (0x27, 0x22); KEYS[0x5A] = (0x0A, 0x0A); KEYS[0x66] = (0x7F, 0x7F)
CTRL = {c: ord(l) - 0x60 for l, c in zip("qwertyuiop", [0x15, 0x1D, 0x24, 0x2D, 0x2C, 0x35, 0x3C, 0x43, 0x44, 0x4D])}
CTRL.update({c: ord(l) - 0x60 for l, c in zip("asdfghjkl", [0x1C, 0x1B, 0x23, 0x2B, 0x34, 0x33, 0x3B, 0x42, 0x4B])})
CTRL.update({c: ord(l) - 0x60 for l, c in zip("zxcvbnm", [0x1A, 0x22, 0x21, 0x2A, 0x32, 0x31, 0x3A])})
CTRL.update({0x54: 0x1B, 0x5B: 0x1D, 0x5D: 0x1C, 0x36: 0x1E, 0x4E: 0x1F})

def model(code, ctrl, ls, rs, caps):
    if code not in KEYS: return 0
    down = lambda s: (s & 3) in (1, 2)
    lo, up = KEYS[code]
    shift = down(ls) or down(rs)
    if down(ctrl): return CTRL.get(code, 0)       # Ctrl wins, Shift does not change it
    if chr(lo).isalpha() and caps & 4: shift = not shift
    return up if shift else lo

def main():
    args = sys.argv[1:]
    asm = args[args.index("--asm") + 1] if "--asm" in args else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
    pos = [a for i, a in enumerate(args) if not a.startswith("--") and (i == 0 or args[i - 1] != "--asm")]
    assets = pos[0] if pos else os.environ.get("ZAZY_ASSETS")
    if not assets or not os.path.isdir(os.path.join(assets, "lib")): sys.exit(__doc__)
    work = tempfile.mkdtemp(prefix="zazy-scan-")
    top = os.path.join(work, "assets"); shutil.copytree(assets, top, ignore=shutil.ignore_patterns("img", "*.bin", "*.rom", "*.lst"))
    d = os.path.join(top, "test", "kb"); os.makedirs(d, exist_ok=True)
    shutil.copy(os.path.join(ROOT, "tests", "scancode", "t.z80"), d)
    r = subprocess.run([asm, "t.z80", "t.bin", "t.sym"], cwd=d, capture_output=True, text=True)
    if r.returncode or not os.path.exists(os.path.join(d, "t.bin")): sys.exit("assemble failed:\n" + r.stdout + r.stderr)
    combos = [(c, l, r_, k) for c in (0, 1) for l in (0, 2) for r_ in (0, 1) for k in (0, 4, 5)]
    run = subprocess.run([RUN, "-m", "20000000", "--dump", "0x8FF0,16", "--dump", "0x9000,%d" % (256 * len(combos)), os.path.join(d, "t.bin")], capture_output=True, text=True)
    if run.returncode != 0: sys.exit("run failed rc=%d\n%s%s" % (run.returncode, run.stdout, run.stderr))
    blocks = {}
    for m in re.finditer(r"@([0-9A-F]{4}):((?: [0-9A-F]{2})+)", run.stderr + run.stdout):
        blocks[int(m.group(1), 16)] = bytes.fromhex(m.group(2).replace(" ", ""))
    if blocks[0x8FF0][15] != 0xEE: sys.exit("driver did not finish (marker %02X; BD = HL/C not kept)" % blocks[0x8FF0][15])
    got = blocks[0x9000]
    names = lambda c: "ctrl=%d lshift=%d rshift=%d caps=%d" % (c[0] & 3 != 0, c[1] & 3 != 0, c[2] & 3 != 0, c[3])
    bad = 0; shown = {}
    for i, c in enumerate(combos):
        for code in range(256):
            want = model(code, *c); g = got[i * 256 + code]
            if g != want:
                bad += 1; key = (names(c))
                shown[key] = shown.get(key, 0) + 1
                if shown[key] <= 2 and len(shown) <= 8: print("  FAIL scan 0x%02X  %-34s got 0x%02X want 0x%02X" % (code, key, g, want))
    print("scancode: %d chars (%d scan codes x %d modifier states), %s" % (len(combos) * 256, 256, len(combos), "ALL OK" if not bad else "%d FAILURES in %d states" % (bad, len(shown))))
    sys.exit(1 if bad else 0)

if __name__ == "__main__":
    main()
