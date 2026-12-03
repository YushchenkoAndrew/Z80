#!/usr/bin/env python3
"""stdin ring buffer / listener test of YOUR lib/KEYBOARD.z80 (+ DEFS.z80, EVENT_LOOP.z80).

  python3 tests/stdin.py /path/to/assets [--asm ASSEMBLER]       (or $ZAZY_ASSETS)

tests/stdin/t.z80 is a standalone image (reset code, RST 0x10 -> port 0, _INTR_LOCK / _INTR_UNLOCK copied from INIT.z80,
your KEYBOARD.z80 and EVENT_LOOP.z80). It checks _ACK_STDIN, @STDIN_GET / PEEK / COUNT / FLUSH / LISTEN / WAKE / DISPATCH,
index wrap-around, a full buffer (255 chars, the rest is dropped), a full event queue, type-ahead, and the real
keyboard interrupt handler @SCAN_CODE_IM (the emulator returns 0x1C = 'a' from IN (0x40)).
"""
import os, re, subprocess, sys, shutil, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN = os.path.join(ROOT, "tools", "z80run")

def main():
    args = sys.argv[1:]
    asm = args[args.index("--asm") + 1] if "--asm" in args else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
    pos = [a for i, a in enumerate(args) if not a.startswith("--") and (i == 0 or args[i - 1] != "--asm")]
    assets = pos[0] if pos else os.environ.get("ZAZY_ASSETS")
    if not assets or not os.path.isdir(os.path.join(assets, "lib")): sys.exit(__doc__)
    work = tempfile.mkdtemp(prefix="zazy-stdin-")
    top = os.path.join(work, "assets"); shutil.copytree(assets, top, ignore=shutil.ignore_patterns("img", "*.bin", "*.rom", "*.lst"))
    d = os.path.join(top, "test", "kb"); os.makedirs(d, exist_ok=True)
    shutil.copy(os.path.join(ROOT, "tests", "stdin", "t.z80"), d)
    r = subprocess.run([asm, "t.z80", "t.bin", "t.sym"], cwd=d, capture_output=True, text=True)
    if r.returncode or not os.path.exists(os.path.join(d, "t.bin")): sys.exit("assemble failed:\n" + r.stdout + r.stderr)
    syms = {l.split()[0]: int(l.split()[1]) for l in open(os.path.join(d, "t.sym"))}
    run = subprocess.run([RUN, "-m", "5000000", "--in", "0x1C", "--dump", "0x8000,64", "--dump", "0x8100,256", "--dump", "0x8200,8", "--dump", "0x8300,8",
                          os.path.join(d, "t.bin")], capture_output=True, text=True)
    if run.returncode != 0: sys.exit("run failed rc=%d\n%s%s" % (run.returncode, run.stdout, run.stderr))
    blocks = {}
    for m in re.finditer(r"@([0-9A-F]{4}):((?: [0-9A-F]{2})+)", run.stderr + run.stdout):
        blocks[int(m.group(1), 16)] = bytes.fromhex(m.group(2).replace(" ", ""))
    R = blocks[0x8000]; w = lambda o: R[o] | R[o + 1] << 8
    echo, mylis = syms["@STDIN_ECHO"], syms["MYLIS"]
    want_a1 = bytes(0x21 + (i % 94) for i in range(255))
    checks = [
        ("terminal output (echo listener)", run.stdout.strip("\n"), "ABC"),
        ("T0 _ACK_STDIN keeps BC DE HL A", (w(32), w(34), w(36), R[38]), (0x1234, 0x5678, 0x9ABC, 0x5A)),
        ("T0 @STDIN_GET keeps BC DE HL, returns the char", (w(40), w(42), w(44), R[46]), (0x1234, 0x5678, 0x9ABC, 0x5A)),
        ("T0 wake-up queued", R[47], 1),
        ("T1 count after 3 chars", R[0], 3),
        ("T1 one dispatch queued for 3 chars", R[1], 1),
        ("T1 pending flag", R[2], 1),
        ("T1 peek", R[3], 0x41), ("T1 peek does not consume", R[4], 3),
        ("T2 pending cleared by the dispatch", R[5], 0), ("T2 buffer drained by the echo listener", R[6], 0),
        ("T2 GET on empty: A = 0", R[7], 0), ("T2 GET on empty: carry clear", R[8], 0),
        ("T3 count when full", R[9], 255), ("T3 drained", w(10), 0x8100 + 255), ("T3 empty after drain", R[12], 0),
        ("T3 chars in order, extra ones dropped", blocks[0x8100][:255], want_a1),
        ("T4 head", R[13], 253), ("T4 tail wrapped", R[14], 2), ("T4 count across the wrap", R[15], 5),
        ("T4 chars across the wrap", blocks[0x8200][:5], b"VWXYZ"),
        ("T5 LISTEN returns the old listener", w(16), echo), ("T5 LISTEN(0) returns MYLIS", w(18), mylis),
        ("T5 no listener: nothing queued", R[20], 0), ("T5 no listener: not pending", R[21], 0), ("T5 type-ahead waits", R[22], 2),
        ("T5 LISTEN wakes for type-ahead", R[23], 1),
        ("T5/T6 custom listener got 12 xy qr", blocks[0x8300][:6], b"12xyqr"),
        ("T6 full event queue: not pending", R[24], 0), ("T6 next char queues the wake-up", R[25], 1),
        ("T7 @SCAN_CODE_IM 'a'", R[26], 0x61), ("T7 repeat gives a char", R[27], 1), ("T7 release gives none", R[28], 1),
        ("T7 key state released", R[29], 0), ("T8 flush", R[30], 0), ("done marker", R[31], 0xEE),
    ]
    bad = 0
    for name, got, want in checks:
        if got != want:
            bad += 1; print("  FAIL %-46s got %r want %r" % (name, got, want))
    print("stdin: %d checks, %s" % (len(checks), "ALL OK" if not bad else "%d FAILURES" % bad))
    sys.exit(1 if bad else 0)

if __name__ == "__main__":
    main()
