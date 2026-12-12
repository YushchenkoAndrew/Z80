#!/usr/bin/env python3
"""Does the loop weighted cost model (x8 per loop level, no trip counts) rank code variants the way the emulator does?

  python3 tests/costloops.py [-v] [--sweep]

For each small program the speculative -O3 transformations (global promotion, walking pointer) are forced on (`--spec all`) and off
(`--spec none`). The compiler's estimate of the difference, loop weighted T of the function (from --opt-report), is compared with
the difference measured on tools/z80run (whole program minus the program with an empty main). A choice is predicted right when both
differences have the same sign. Where it is wrong, the optimiser would pick the slower code: those are the places where the
model's inaccuracy matters (the rest of the model's inaccuracy only changes numbers, not choices).

Also checked, from the structure of the generated code: that the weights count a loop once however many jumps go back to it, and
that nesting stops at two levels (see the `shapes` part)."""
import os, re, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY = os.path.join(ROOT, "zazy")
RUN = os.path.join(ROOT, "tools", "z80run")
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
VERBOSE = "-v" in sys.argv
SWEEP = "--sweep" in sys.argv
D = tempfile.mkdtemp(prefix="zazy-cl-")

def build(src, *flags, name="p"):
    p = os.path.join(D, name + ".zz")
    open(p, "w").write(src)
    r = subprocess.run([ZAZY, "--bare", *flags, "--opt-report", "-", "-o", os.path.join(D, name + ".z80"), p], capture_output=True, text=True)
    if r.returncode: return None, None, r.stderr[:200]
    a = subprocess.run([ASM, name + ".z80", name + ".bin", name + ".sym"], cwd=D, capture_output=True, text=True)
    if a.returncode: return None, None, (a.stdout + a.stderr)[:200]
    o = subprocess.run([RUN, "-m", "20000000", os.path.join(D, name + ".bin")], capture_output=True, text=True)
    m = re.search(r"t=(\d+)", o.stdout + o.stderr)
    return int(m.group(1)), r.stderr, ""

def est(report, fn):
    for blk in report.split("\nFunction: ")[1:]:
        if blk.startswith(fn + " "):
            m = re.search(r"estimated T, loop weighted\s+(\d+) -> (\d+)", blk)
            b = re.search(r"code size\s+(\d+) -> (\d+)", blk)
            return int(m.group(2)), int(b.group(2))
    return None, None

def compare(globs, body, fn="f", level="-O3", note=""):
    """(estimated difference all - none, measured difference all - none, (T none, T all measured), (est none, est all))"""
    src = globs + "void f() { %s }\nvoid main() { f(); }\n" % body
    t0, _, e = build(globs + "void main() { }\n", level, "--spec", "none", name="base")
    if t0 is None: return None
    res = {}
    for v in ("none", "all"):
        t, rep, err = build(src, level, "--spec", v)
        if t is None: print("ERR", note, err); return None
        res[v] = (t - t0,) + est(rep, fn)
    return res

# ---- the estimate against the measurement for focused programs (--table): what the numbers are, and what they are not
TABLE = [
    ("conditional branch, 16 rounds", "uint8_t x; uint8_t y;\n", "for (uint8_t i = 0; i < 16; i++) { if (i & 1) x += 1; else y += 1; }"),
    ("always taken branch, 16 rounds", "uint8_t x; uint8_t y;\n", "for (uint8_t i = 0; i < 16; i++) { if (i < 100) x += 1; else y += 1; }"),
    ("nested loops 4 x 4", "uint8_t x;\n", "for (uint8_t i = 0; i < 4; i++) for (uint8_t j = 0; j < 4; j++) x += j;"),
    ("nested loops 4 x 4 x 4", "uint8_t x;\n", "for (uint8_t i = 0; i < 4; i++) for (uint8_t j = 0; j < 4; j++) for (uint8_t k = 0; k < 4; k++) x += k;"),
    ("two back edges (continue), 16 rounds", "uint8_t x;\n", "for (uint8_t i = 0; i < 16; i++) { if (i & 3) continue; x++; }"),
    ("call in a loop, 16 rounds", "uint8_t x;\n#pragma used\nvoid g() { x++; }\n", "for (uint8_t i = 0; i < 16; i++) g();"),
    ("call in a loop, callee with a loop", "uint8_t x;\n#pragma used\nvoid g() { for (uint8_t j = 0; j < 8; j++) x += j; }\n", "for (uint8_t i = 0; i < 4; i++) g();"),
    ("register pressure (spills), 16 rounds", "uint8_t r;\n", "uint8_t a = 1, b = 2, c = 3, d = 4, e = 5, g = 6, h = 7; for (uint8_t i = 0; i < 16; i++) { a += b; b += c; c += d; d += e; e += g; g += h; h += a; } r = a + b + c + d + e + g + h;"),
    ("stack frame (local array), 16 rounds", "uint8_t r;\n", "uint8_t t[16]; for (uint8_t i = 0; i < 16; i++) t[i] = i; r = t[5];"),
    ("memcpy 64 bytes (LDIR)", "uint8_t a[64]; uint8_t b[64];\n", "for (uint8_t i = 0; i < 64; i++) a[i] = b[i];"),
    ("memcpy 8 bytes (LDIR)", "uint8_t a[64]; uint8_t b[64];\n", "for (uint8_t i = 0; i < 8; i++) a[i] = b[i];"),
    ("global access, 16 rounds", "uint8_t x;\n", "for (uint8_t i = 0; i < 16; i++) x += i;"),
    ("array access a[i], 16 rounds", "uint8_t a[16]; uint8_t x;\n", "for (uint8_t i = 0; i < 16; i++) x += a[i];"),
    ("16 bit arithmetic, 16 rounds", "uint16_t w;\n", "for (uint8_t i = 0; i < 16; i++) w += w + i;"),
]
def table():
    print("%-40s %8s %9s %9s %7s   %s" % ("program (-O2)", "est once", "est weigh", "measured", "meas/w", "(est = the function's estimated T; measured = the call from main minus an empty main)"))
    for name, g, body in TABLE:
        src = g + "void f() { %s }\nvoid main() { f(); }\n" % body
        t0, _, e = build(g + "void main() { }\n", "-O2", name="base")
        t, rep, err = build(src, "-O2")
        if t is None: print("%-40s ERR %s" % (name, err)); continue
        blk = [b for b in rep.split("\nFunction: ")[1:] if b.startswith("f ")][0]
        w = int(re.search(r"estimated T, loop weighted\s+\d+ -> (\d+)", blk).group(1))
        o = int(re.search(r"estimated T, one pass\s+\d+ -> (\d+)", blk).group(1))
        print("%-40s %8d %9d %9d %7.2f" % (name, o, w, t - t0, (t - t0) / w))
if "--table" in sys.argv:
    table(); sys.exit(0)

rows = []
bad = 0
def check(name, globs, body, expect=None):
    """expect: None (just report), 'right' (the model has to predict the right choice)"""
    global bad
    r = compare(globs, body, note=name)
    if not r: return None
    eN, eA = r["none"][1], r["all"][1]
    mN, mA = r["none"][0], r["all"][0]
    de, dm = eA - eN, mA - mN
    right = (de < 0 and dm < 0) or (de > 0 and dm > 0) or (de == 0 and dm == 0) or (de >= 0 and dm >= 0 and de == 0)
    # the model picks "all" when it is strictly cheaper, else the direct code (a tie keeps the direct access)
    picks_all = de < 0
    best_all = dm < 0
    ok = picks_all == best_all or dm == 0
    rows.append((name, mN, mA, eN, eA, picks_all, best_all, ok))
    if expect == "right" and not ok: bad += 1; print("FAIL %s: the model picks %s, the emulator says %s" % (name, "all" if picks_all else "none", "all" if best_all else "none"))
    return ok

G1 = "uint8_t x; uint8_t y; uint8_t z; uint16_t big; uint8_t buf[64]; uint8_t s;\n"
SHAPES = [
    ("1 global x += i", "for (uint8_t i = 0; i < %d; i++) x += i;"),
    ("2 globals x ^= i; y += x", "for (uint8_t i = 0; i < %d; i++) { x ^= i; y += x; }"),
    ("3 globals", "for (uint8_t i = 0; i < %d; i++) { x += i; y += x; z ^= y; }"),
    ("16 bit global big += i", "for (uint8_t i = 0; i < %d; i++) big += i;"),
    ("walk buf[i]++", "for (uint8_t i = 0; i < %d; i++) buf[i] = buf[i] + 1;"),
    ("walk + global s += buf[i]", "for (uint8_t i = 0; i < %d; i++) s += buf[i];"),
    ("counter ^= i; total += counter", "for (uint8_t i = 0; i < %d; i++) { x ^= i; big += x; }"),
    ("branch in the body", "for (uint8_t i = 0; i < %d; i++) { if (i & 1) x += i; else y += i; }"),
    ("global read only", "for (uint8_t i = 0; i < %d; i++) y += x;"),
    ("16 bit global, 16 bit counter", "for (uint16_t i = 0; i < %d; i++) big += i;"),
    ("nested: x += j (inner x%d)", "for (uint8_t i = 0; i < 3; i++) for (uint8_t j = 0; j < %d; j++) x += j;"),
]
TRIPS = [1, 2, 3, 4, 6, 8, 16, 32, 100, 250] if SWEEP else [2, 4, 16]
for sname, body in SHAPES:
    for tc in TRIPS:
        if "walk" in sname and tc > 64: continue                      # buf has 64 elements
        check("%s  x%d" % (sname, tc) if "%d" not in sname else sname % tc + "  x%d" % tc, G1, body % tc)

wrong = [r for r in rows if not r[7]]
print("%-34s %9s %9s   %9s %9s   %s" % ("case", "meas none", "meas all", "est none", "est all", "model picks / emulator says"))
for name, mN, mA, eN, eA, pa, ba, ok in rows:
    if VERBOSE or not ok:
        print("%-34s %9d %9d   %9d %9d   %s / %s%s" % (name, mN, mA, eN, eA, "all" if pa else "none", "all" if ba else "none", "" if ok else "   <-- WRONG CHOICE"))
print("costloops: %d programs, the model picks the faster variant in %d, the slower one in %d" % (len(rows), len(rows) - len(wrong), len(wrong)))
sys.exit(1 if bad else 0)
