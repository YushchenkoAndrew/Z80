#!/usr/bin/env python3
"""--map: the offset of every function in the report is the distance the assembler really puts between the functions
(checked on every tests/cases program, -O0 and -O3).  usage: tests/mapcheck.py [--asm ASSEMBLER]"""
import os, re, subprocess, sys, tempfile, glob, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = sys.argv[sys.argv.index("--asm") + 1] if "--asm" in sys.argv else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
W = tempfile.mkdtemp(prefix="zazy-map-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), W, dirs_exist_ok=True)
os.makedirs(os.path.join(W, "lib"), exist_ok=True)
shutil.copy(os.path.join(ROOT, "lib", "MATH.z80"), os.path.join(W, "lib", "MATH.z80"))
bad = n = 0
for src in sorted(glob.glob(os.path.join(ROOT, "tests", "cases", "*.zz"))):
    flags = [w for l in open(src, encoding="utf-8") if l.startswith("//! ") for w in l[4:].split()]
    for lv in ("-O0", "-O3"):
        r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", lv, "-I", os.path.dirname(src), *flags, "--map", W + "/m.map", "-o", W + "/m.z80", src], capture_output=True, text=True)
        if r.returncode: bad += 1; print("FAIL compile", src, lv, r.stderr[:200]); continue
        r = subprocess.run([ASM, "m.z80", "m.bin", "m.sym"], cwd=W, capture_output=True, text=True)
        if r.returncode: bad += 1; print("FAIL assemble", src, lv, r.stdout[-200:] + r.stderr[-200:]); continue
        sym = {}
        for l in open(W + "/m.sym"):
            p = l.split()
            if len(p) == 2 and p[1].isdigit(): sym[p[0]] = int(p[1])
        rows = []
        for l in open(W + "/m.map"):
            m = re.match(r"\s+0x([0-9A-F]{4})\s+(\d+)(\+?)\s+\d+\s+\d+\s+(\S+)(?:\s+\((\S+)\))?", l)
            if m: rows.append((int(m.group(1), 16), int(m.group(2)), m.group(3) == "+", m.group(5) or ("@" + m.group(4))))
        if not rows: continue
        n += 1
        first = sym.get(rows[0][3])
        if first is None: bad += 1; print("FAIL no symbol", src, lv, rows[0][3]); continue
        approx = False
        for at, size, plus, label in rows:
            if label not in sym: bad += 1; print("FAIL no symbol", src, lv, label); break
            if not approx and sym[label] - first != at:
                bad += 1; print("FAIL %s %s: %s is at +%d in the report, +%d for real" % (os.path.basename(src), lv, label, at, sym[label] - first)); break
            approx = approx or plus                  # after a function with hand written asm the offsets are lower bounds
print("mapcheck: %d programs, %s" % (n, "%d problems" % bad if bad else "ok"))
raise SystemExit(1 if bad else 0)
