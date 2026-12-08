#!/usr/bin/env python3
"""Optimiser checks.

  python3 tests/opt.py [--asm PATH] [--table]

1. every tests/cases/*.zz is compiled at -O0, -O1, -O2 and -O3, executed on tools/z80run and the output of
   the three runs must be identical (and equal to the expected text of the case)
2. tests/opt/*.zz: which functions survive dead function removal (`//= keep:` / `//= gone:` lines name the labels)
3. -O1 / -O2 / -O3 must never be bigger than -O0 (--table prints the sizes and T-states per case)
"""
import glob, os, re, shutil, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY, RUN = os.path.join(ROOT, "zazy"), os.path.join(ROOT, "tools", "z80run")
LEVELS = ("-O0", "-O1", "-O2", "-O3")

def expected(path):
    return "".join(l[3:].lstrip(" ").rstrip("\n") + "\n" for l in open(path, encoding="utf-8") if l.startswith("//>"))

def build(src, work, asm, level):
    base = os.path.splitext(os.path.basename(src))[0] + level
    z80, binf = os.path.join(work, base + ".z80"), os.path.join(work, base + ".bin")
    flags = [w for l in open(src, encoding="utf-8") if l.startswith("//! ") for w in l[4:].split()]     # `//! --heap`: options of this case only
    r = subprocess.run([ZAZY, "--bare", level, *flags, "-I", os.path.dirname(src), "-o", z80, src], capture_output=True, text=True)
    if r.returncode: return None, "COMPILE " + r.stdout + r.stderr
    r = subprocess.run([asm, base + ".z80", base + ".bin", base + ".sym"], cwd=work, capture_output=True, text=True)
    if r.returncode or not os.path.exists(binf): return None, "ASM " + r.stdout + r.stderr
    return z80, binf

def run(binf):
    r = subprocess.run([RUN, "-m", "5000000", binf], capture_output=True)
    t = re.search(r"t=(\d+)", r.stderr.decode())
    return r.returncode, r.stdout.decode("latin1"), int(t.group(1)) if t else 0, os.path.getsize(binf)

def main():
    a = sys.argv[1:]
    asm = a[a.index("--asm") + 1] if "--asm" in a else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
    work = tempfile.mkdtemp(prefix="zazy-opt-")
    shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)
    os.makedirs(os.path.join(work, "lib"), exist_ok=True)
    shutil.copy(os.path.join(ROOT, "lib", "MATH.z80"), os.path.join(work, "lib", "MATH.z80"))
    bad, rows = 0, []
    for src in sorted(glob.glob(os.path.join(ROOT, "tests", "cases", "*.zz"))):
        name, want, res = os.path.basename(src), expected(src), []
        for lv in LEVELS:
            z80, binf = build(src, work, asm, lv)
            if z80 is None: print("FAIL", name, lv, binf.strip()[:300]); bad += 1; break
            res.append(run(binf))
        else:
            if any(r[0] or r[1] != want for r in res):
                bad += 1; print("FAIL %s: output differs between levels (%s)" % (name, ", ".join("%s %s" % (l, "ok" if not r[0] and r[1] == want else "WRONG") for l, r in zip(LEVELS, res))))
            if any(r[3] > res[0][3] for r in res[1:]):
                bad += 1; print("FAIL %s: optimised code is bigger (%s bytes)" % (name, " / ".join(str(r[3]) for r in res)))
            rows.append((name, res))
    for src in sorted(glob.glob(os.path.join(ROOT, "tests", "opt", "*.zz"))):
        text = open(src).read()
        keep = [w for m in re.findall(r"^//= keep:(.*)$", text, re.M) for w in m.split()]
        gone = [w for m in re.findall(r"^//= gone:(.*)$", text, re.M) for w in m.split()]
        for lv in LEVELS:
            z80, binf = build(src, work, asm, lv)
            if z80 is None: print("FAIL", src, lv, binf.strip()[:300]); bad += 1; continue
            labels = set(re.findall(r"^([@\w]+):", open(z80).read(), re.M))
            for w in keep:
                if w not in labels: bad += 1; print("FAIL %s %s: %s was removed" % (os.path.basename(src), lv, w))
            if lv != "-O0":
                for w in gone:
                    if w in labels: bad += 1; print("FAIL %s %s: %s should be gone" % (os.path.basename(src), lv, w))
            else:
                for w in gone:
                    if w != "@static_unused" and w not in labels: bad += 1; print("FAIL %s -O0: %s must stay at -O0" % (os.path.basename(src), w))
    # a short jump over bodies of every size around the JR limit (127 / 128 bytes) must stay correct
    for k in range(6, 30):
        for z in (0, 1):
            body = "".join("    g = g + %d;\n" % (i % 7 + 2) for i in range(k))
            want = (5 + (sum(i % 7 + 2 for i in range(k)) if z else 0)) & 255
            prog = "uint8_t g; uint8_t z;\nvoid main() {\n  g = 5; z = %d;\n  if (z) {\n%s  }\n  putc(g);\n}\n" % (z, body)
            src = os.path.join(work, "jr.zz")
            open(src, "w").write(prog)
            for lv in LEVELS:
                z80, binf = build(src, work, asm, lv)
                if z80 is None: print("FAIL jr k=%d %s %s" % (k, lv, binf.strip()[:200])); bad += 1; continue
                r = run(binf)
                if r[0] or r[1] != chr(want):
                    bad += 1; print("FAIL jr range: %d statements, z=%d, %s: got %r want %r" % (k, z, lv, r[1], chr(want)))

    # `#pragma define NAME` is emitted as `DEFINE NAME` on top of the INCLUDEs (source order, duplicates once)
    src = os.path.join(work, "pr.zz")
    open(src, "w").write('#pragma define WANT_A\n#include "lib_x.z80"\n#pragma define WANT_B\n#pragma define WANT_A\nvoid main() { }\n')
    out = subprocess.run([ZAZY, "-o", os.path.join(work, "pr.z80"), src], capture_output=True, text=True)
    top = open(os.path.join(work, "pr.z80")).read().split(";; Variables")[0] if out.returncode == 0 else out.stderr
    src2 = os.path.join(work, "pr2.zz")
    open(src2, "w").write('#pragma asm ALLOWED_INTERRUPTS EQU IM_RTC | IM_KEYBOARD\n#include "lib_x.z80"\n#pragma asm FOO EQU 5\nvoid main() { }\n')
    out2 = subprocess.run([ZAZY, "-o", os.path.join(work, "pr2.z80"), src2], capture_output=True, text=True)
    top2 = open(os.path.join(work, "pr2.z80")).read().split(";; Variables")[0] if out2.returncode == 0 else out2.stderr
    if 'INCLUDE "lib/INIT.z80"\nALLOWED_INTERRUPTS EQU IM_RTC | IM_KEYBOARD\nINCLUDE "lib_x.z80"\nFOO EQU 5\n' not in top2:
        bad += 1; print("FAIL #pragma asm: unexpected output order\n" + top2)
    for want in ('\nDEFINE WANT_A\nDEFINE WANT_B\n\nINCLUDE "lib/INIT.z80"\nINCLUDE "lib_x.z80"\n',):
        if want not in top or top.count("DEFINE WANT_A") != 1:
            bad += 1; print("FAIL #pragma define: unexpected output order\n" + top)

    if "--table" in a:
        print("%-22s %8s %8s %8s %8s   %10s %10s %10s %10s" % ("case", "O0 B", "O1 B", "O2 B", "O3 B", "O0 T", "O1 T", "O2 T", "O3 T"))
        tot = [0] * 8
        for name, res in rows:
            v = [r[3] for r in res] + [r[2] for r in res]
            tot = [x + y for x, y in zip(tot, v)]
            print("%-22s %8d %8d %8d %8d   %10d %10d %10d %10d" % ((name,) + tuple(v)))
        print("%-22s %8d %8d %8d %8d   %10d %10d %10d %10d" % (("total",) + tuple(tot)))
        pct = lambda a, b: 100.0 * (a - b) / b
        print("size  -O1 %+.1f%%  -O2 %+.1f%%  -O3 %+.1f%%   time  -O1 %+.1f%%  -O2 %+.1f%%  -O3 %+.1f%%" % (pct(tot[1], tot[0]), pct(tot[2], tot[0]), pct(tot[3], tot[0]), pct(tot[5], tot[4]), pct(tot[6], tot[4]), pct(tot[7], tot[4])))
    print("opt: %d cases x 4 levels, %d problem(s)" % (len(rows), bad))
    shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if bad else 0)

main()
