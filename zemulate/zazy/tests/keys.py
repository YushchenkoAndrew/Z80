#!/usr/bin/env python3
"""Typing test of YOUR lib/KEYBOARD.z80 through the real keyboard interrupt: python3 tests/keys.py /path/to/assets [--asm ASSEMBLER]

Feeds PS/2 set 2 byte streams (make, F0 + code = break, repeat = auto repeat) to @SCAN_CODE_IM one byte per interrupt and checks the chars
that arrive in stdin, e.g. Shift down, 'a' down, 'a' up, Shift up -> "A"."""
import os, re, subprocess, sys, shutil, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN = os.path.join(ROOT, "tools", "z80run")
LS, RS, CT, CAPS = 0x12, 0x59, 0x14, 0x58
K = dict(a=0x1C, b=0x32, c=0x21, h=0x33, i=0x43, one=0x16, two=0x1E, semi=0x4C, quote=0x52, comma=0x41, minus=0x4E, enter=0x5A, space=0x29, bksp=0x66, tab=0x0D)
def tap(k): return [k, 0xF0, k]              # key down, key up
def hold(k, n): return [k] * n + [0xF0, k]   # key down, auto repeat, key up
CASES = [
    ("plain a",                            [K["a"], 0xF0, K["a"]],                                      b"a"),
    ("Shift+a",                            [LS] + tap(K["a"]) + [0xF0, LS],                             b"A"),
    ("Shift+1",                            [LS] + tap(K["one"]) + [0xF0, LS],                           b"!"),
    ("Shift+2",                            [LS] + tap(K["two"]) + [0xF0, LS],                           b"@"),
    ("Shift+;",                            [LS] + tap(K["semi"]) + [0xF0, LS],                          b":"),
    ("Shift+'",                            [LS] + tap(K["quote"]) + [0xF0, LS],                         b'"'),
    ("Shift+,",                            [LS] + tap(K["comma"]) + [0xF0, LS],                         b"<"),
    ("Shift+-",                            [LS] + tap(K["minus"]) + [0xF0, LS],                         b"_"),
    ("right Shift+a",                      [RS] + tap(K["a"]) + [0xF0, RS],                             b"A"),
    ("Hi (shift released, then i)",        [LS] + tap(K["h"]) + [0xF0, LS] + tap(K["i"]),               b"Hi"),
    ("Shift up before the key up",         [LS, K["a"], 0xF0, LS, 0xF0, K["a"]],                        b"A"),
    ("Shift+a auto repeat x3",             [LS] + hold(K["a"], 3) + [0xF0, LS],                         b"AAA"),
    ("Shift held, a then b rolling",       [LS, K["a"], K["b"], 0xF0, K["a"], 0xF0, K["b"], 0xF0, LS],  b"AB"),
    ("a then Shift then b",                tap(K["a"]) + [LS] + tap(K["b"]) + [0xF0, LS],               b"aB"),
    ("a held, Shift pressed, a repeats",   [K["a"], LS, K["a"], 0xF0, K["a"], 0xF0, LS],                b"aA"),
    ("two Shifts, one released",           [LS, RS, 0xF0, LS] + tap(K["a"]) + [0xF0, RS],               b"A"),
    ("Shift+Enter / Tab / Space / Bksp",   [LS] + tap(K["enter"]) + tap(K["tab"]) + tap(K["space"]) + tap(K["bksp"]) + [0xF0, LS], b"\n\t \x7f"),
    ("Ctrl+a = 0x01",                      [CT] + tap(K["a"]) + [0xF0, CT],                             b"\x01"),
    ("Ctrl+Shift+a = 0x01",                [CT, LS] + tap(K["a"]) + [0xF0, LS, 0xF0, CT],               b"\x01"),
    ("Caps Lock then a",                   tap(CAPS) + tap(K["a"]),                                     b"A"),
    ("Caps Lock + Shift+a",                tap(CAPS) + [LS] + tap(K["a"]) + [0xF0, LS],                 b"a"),
    ("Caps Lock + 1 (no effect)",          tap(CAPS) + tap(K["one"]),                                   b"1"),
    ("Caps Lock + Shift+1",                tap(CAPS) + [LS] + tap(K["one"]) + [0xF0, LS],               b"!"),
    ("Caps Lock off again",                tap(CAPS) + tap(CAPS) + tap(K["a"]),                         b"a"),
    ("Caps Lock held down while typing",   [CAPS] + tap(K["a"]) + [0xF0, CAPS],                         b"A"),
    ("release of a key never pressed",    [0xF0, K["b"]] + tap(K["a"]),                                b"a"),
    ("release flag is used up by one code",[K["a"], 0xF0, K["a"], K["a"]],                             b"aa"),
    ("extended E0 prefix is skipped",      [0xE0, K["a"], 0xE0, 0xF0, K["a"]],                          b"a"),
]

def main():
    args = sys.argv[1:]
    asm = args[args.index("--asm") + 1] if "--asm" in args else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
    pos = [a for i, a in enumerate(args) if not a.startswith("--") and (i == 0 or args[i - 1] != "--asm")]
    assets = pos[0] if pos else os.environ.get("ZAZY_ASSETS")
    if not assets or not os.path.isdir(os.path.join(assets, "lib")): sys.exit(__doc__)
    work = tempfile.mkdtemp(prefix="zazy-keys-")
    top = os.path.join(work, "assets"); shutil.copytree(assets, top, ignore=shutil.ignore_patterns("img", "*.bin", "*.rom", "*.lst"))
    d = os.path.join(top, "test", "kb"); os.makedirs(d, exist_ok=True)
    shutil.copy(os.path.join(ROOT, "tests", "keys", "t.z80"), d)
    r = subprocess.run([asm, "t.z80", "t.bin", "t.sym"], cwd=d, capture_output=True, text=True)
    if r.returncode or not os.path.exists(os.path.join(d, "t.bin")): sys.exit("assemble failed:\n" + r.stdout + r.stderr)
    bad = 0
    for name, seq, want in CASES:
        stream = seq + [0x00] * (48 - len(seq))
        run = subprocess.run([RUN, "-m", "5000000", "--in-seq", ",".join(str(x) for x in stream), "--dump", "0x8FF0,16", "--dump", "0x9000,32", os.path.join(d, "t.bin")], capture_output=True, text=True)
        if run.returncode != 0: sys.exit("run failed rc=%d\n%s%s" % (run.returncode, run.stdout, run.stderr))
        blocks = {int(m.group(1), 16): bytes.fromhex(m.group(2).replace(" ", "")) for m in re.finditer(r"@([0-9A-F]{4}):((?: [0-9A-F]{2})+)", run.stderr + run.stdout)}
        if blocks[0x8FF0][15] != 0xEE: sys.exit("driver did not finish")
        got = blocks[0x9000].rstrip(b"\0")
        if got != want:
            bad += 1; print("  FAIL %-38s got %r want %r" % (name, got, want))
    print("keys: %d typing sequences, %s" % (len(CASES), "ALL OK" if not bad else "%d FAILURES" % bad))
    sys.exit(1 if bad else 0)

if __name__ == "__main__":
    main()
