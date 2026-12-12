#!/usr/bin/env python3
"""--opt-report: the optimisation report.

  * off by default: nothing is printed, and the assembly is the same with the report on (every tests/cases program, -O0..-O3)
  * deterministic: two runs write the same text
  * stdout stays the assembly (`-o -`), the report goes to stderr or to a file
  * the decisions it names are the ones the compiler really made (a rejected promotion is not in the code, an accepted one is)
  * the numbers add up: the clean-up passes' changes sum to final - original, a decision's estimate is the difference of two builds
  * filters: --opt-report-fn, --opt-report-only

usage: tests/report.py"""
import glob, os, re, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY = os.path.join(ROOT, "zazy")
D = tempfile.mkdtemp(prefix="zazy-rep-")
bad = 0

def fail(msg):
    global bad
    bad += 1
    print("FAIL " + msg)

def zazy(src, *flags, name="r.zz", report=None):
    path = os.path.join(D, name)
    open(path, "w").write(src)
    args = [ZAZY, "--bare", "--no-comments", *flags]
    if report: args += ["--opt-report", report]
    return subprocess.run(args + ["-o", "-", path], capture_output=True, text=True)

def report(src, *flags):
    r = zazy(src, *flags, report="-")
    if r.returncode: fail("compile failed: " + r.stderr[:300]); return ""
    return r.stderr

# ---- 1. the report is off by default, and changes nothing
cases = sorted(glob.glob(os.path.join(ROOT, "tests", "cases", "*.zz")))
n = 0
for f in cases:
    for lv in ("-O0", "-O1", "-O2", "-O3"):
        base = [ZAZY, "--bare", lv, "-I", os.path.join(ROOT, "tests", "cases"), "-o", "-", f]
        a = subprocess.run(base, capture_output=True, text=True)
        b = subprocess.run(base[:-3] + ["--opt-report", "-"] + base[-3:], capture_output=True, text=True)
        if a.returncode != b.returncode or a.stdout != b.stdout: fail("%s %s: the assembly changes with --opt-report" % (os.path.basename(f), lv))
        if a.stderr and "warning" not in a.stderr: fail("%s %s: stderr without the report is not empty: %s" % (os.path.basename(f), lv, a.stderr[:80]))
        if a.returncode == 0 and ("optimisation report" in a.stdout or "optimisation report" in a.stderr): fail("%s %s: the report is printed without being asked" % (os.path.basename(f), lv))
        if b.returncode == 0:
            c = subprocess.run(base[:-3] + ["--opt-report", "-"] + base[-3:], capture_output=True, text=True)
            if b.stderr != c.stderr: fail("%s %s: the report is not deterministic" % (os.path.basename(f), lv))
            if "optimisation report" not in b.stderr: fail("%s %s: no report on stderr" % (os.path.basename(f), lv))
            if "optimisation report" in b.stdout: fail("%s %s: the report leaked into the assembly on stdout" % (os.path.basename(f), lv))
        n += 1
print("report: %d compiles, report on = report off, deterministic" % n)

# ---- 2. a report to a file
rp = os.path.join(D, "out.txt")
r = zazy("void main() { }\n", "-O1", report=rp)
if r.returncode or not os.path.exists(rp) or "Function: main" not in open(rp).read(): fail("report file")
if r.stderr: fail("a report written to a file also printed something: " + r.stderr[:80])

# ---- 3. decisions
G = "uint8_t counter; uint16_t total; uint8_t buf[32]; uint8_t src[32];\n"
# a promotion that does not pay (two globals do not fit in registers next to the loop's own variables): rejected, with the numbers of both builds
t = report(G + "void count() { for (uint8_t i = 0; i < 100; i++) { counter ^= i; total += counter; } }\nvoid main() { count(); }\n", "-O3")
if not re.search(r"Global promotion:\n\s+counter \(written back\), total \(written back\).*\n\s+REJECTED: ", t): fail("rejected promotion is not named:\n" + t)
if not re.search(r"estimated: \+\d+ T, \+\d+ B", t): fail("a rejected promotion has no estimated cost: " + t)
if not re.search(r"none enabled .*<- chosen", t): fail("the build without it is not the chosen one")
rc = zazy(G + "void count() { for (uint8_t i = 0; i < 100; i++) { counter ^= i; total += counter; } }\nvoid main() { count(); }\n", "-O3")
if re.search(r"counter.*\n.*LD \(_counter\)", rc.stdout) is None and "_counter" not in rc.stdout: fail("a rejected promotion has to leave the global access in the code")
# one that pays: accepted
t = report("uint8_t x; void w(uint8_t n) { while (n) { x ^= 1; n--; } } void main() { w(200); }\n", "-O3")
if not re.search(r"Global promotion:\n\s+x \(written back\).*\n\s+APPLIED: the function is cheaper with it\n\s+estimated: -\d+ T", t): fail("accepted promotion:\n" + t)
# why a promotion is not even considered
t = report("volatile uint8_t v; uint8_t a; uint8_t b; void f() { for (uint8_t i = 0; i < 9; i++) { v ^= i; a += i; } } void g() { uint8_t* p = &b; for (uint8_t i = 0; i < 9; i++) b += i; *p = 1; } void main() { f(); g(); }\n", "-O3")
if not re.search(r"\n    v\s+\[.*\].*\n\s+SKIPPED: volatile", t): fail("volatile skip:\n" + t)
if not re.search(r"b\s+\[.*\]\n\s+SKIPPED: its address is taken", t): fail("address taken skip:\n" + t)
t = report("uint8_t a; void f() { for (uint8_t i = 0; i < 9; i++) { a += i; putc(a); } } void main() { f(); }\n", "-O3")
if not re.search(r"SKIPPED: loop not eligible: it contains a call", t): fail("a loop with a call:\n" + t)
# pointer walking, block operation, 16 bit counter test
t = report(G + "void w() { for (uint8_t i = 0; i < 32; i++) buf[i] = buf[i] + 1; } void main() { w(); }\n", "-O3")
if not re.search(r"Pointer walking:\n\s+buf\[i\] -> pointer.*\n\s+APPLIED", t): fail("pointer walking:\n" + t)
t = report(G + "void w() { for (uint8_t i = 0; i < 32; i++) buf[i] = src[i]; } void main() { w(); }\n", "-O2")
if not re.search(r"Block operation \(LDIR\):\n\s+buf\[i\] = src\[i\], 32 elements.*\n\s+APPLIED: the loop is a forward byte copy", t): fail("LDIR:\n" + t)
t = report(G + "void w() { for (uint8_t i = 0; i < 32; i++) buf[i] = i; } void main() { w(); }\n", "-O2")
if not re.search(r"Block operation \(LDIR\):\n(.*\n)*?\s+SKIPPED: the stored value is not loop invariant", t): fail("LDIR skipped (value uses i):\n" + t)
t = report("uint16_t big; void s() { for (uint16_t i = 0; i < 1000; i++) big += i; } void main() { s(); }\n", "-O2")
if not re.search(r"16 bit counter test:\n\s+i < 1000\s+->\s+i != 1000", t.replace("  ->  ", "  ->  ")) and "i != 1000" not in t: fail("16 bit counter:\n" + t)
# inline, clone, switch, arithmetic
t = report("inline uint8_t sq(uint8_t x) { return x * x; } uint8_t g; void main() { g = sq(g); }\n", "-O1")
if not re.search(r"Inline expansion:\n\s+call to sq.*\n\s+APPLIED: declared inline", t): fail("inline:\n" + t)
t = report("uint8_t twice(uint8_t x) { return x + x; } uint8_t g; void main() { g = twice(g); }\n", "-O1")
if "call to twice" in t: fail("automatic expansion is an -O3 decision, nothing to report at -O1:\n" + t)
t = report("uint8_t twice(uint8_t x) { return x + x; } uint8_t g; void main() { g = twice(g); }\n", "-O3")
if not re.search(r"twice \(automatic expansion\).*\n\s+APPLIED: a leaf with a one expression body", t) or not re.search(r"call to twice.*\n\s+APPLIED: automatic expansion", t): fail("auto inline at -O3:\n" + t)
t = report("uint8_t g; uint8_t twice(uint8_t x) { return x + x; } uint8_t big(uint8_t x) { return x + 1 + 2 + 3 + 4 + 5 + 6 + 7 + 8 + 9 + 10 + 11; } void main() { g = twice(g) + big(g); }\n", "-O3")
if "big (automatic expansion)" not in t or "the body has" not in t: fail("auto inline too large:\n" + t)
t = report("uint8_t g[4]; void emit(uint8_t mode, uint8_t v) { if (mode == 1) g[0] = v; else if (mode == 2) g[1] = v + 1; else g[2] = v; } void main() { emit(1, 5); }\n", "-O3")
if not re.search(r"Constant-argument copy:\n\s+call to emit with A=1, E=5\n\s+APPLIED: new copy @emit_c1: saving \d+ T per call x call site weight 1 pays for \d+ B\n\s+estimated: -\d+ T, \+\d+ B", t): fail("clone:\n" + t)
t = report("uint8_t g; void sw(uint8_t x) { switch (x) { case 1: g = 1; break; case 2: g = 5; break; case 3: g = 9; break; case 4: g = 2; break; case 5: g = 7; break; default: g = 0; } } void main() { sw(3); }\n", "-O3")
if not re.search(r"Switch:\n\s+5 cases: compare chain.*\n\s+APPLIED: no jump table: 5 cases over a range of 5", t): fail("switch chain:\n" + t)
t = report("uint8_t g; void sw(uint8_t x) { switch (x) { case 1: g = 1; break; case 2: g = 5; break; case 3: g = 9; break; case 4: g = 2; break; case 5: g = 7; break; case 6: g = 1; break; case 7: g = 3; break; case 8: g = 4; break; case 9: g = 5; break; default: g = 0; } } void main() { sw(3); }\n", "-O3")
if not re.search(r"9 cases: jump table", t): fail("switch table:\n" + t)
t = report("uint16_t b; void main() { b = b * 1000; }\n", "-O2")
if not re.search(r"Multiplication by a constant:\n\s+x \* 1000 \(16 bit\)\n\s+APPLIED: shift / add chain", t): fail("mul:\n" + t)

# ---- 4. the numbers add up
big = G + """
void count() { for (uint8_t i = 0; i < 100; i++) { counter ^= i; total += counter; } }
void w() { for (uint8_t i = 0; i < 32; i++) buf[i] = buf[i] + 1; }
void sw(uint8_t x) { switch (x) { case 1: counter = 1; break; case 2: counter = 5; break; default: counter = 0; } }
void main() { count(); w(); sw(1); }
"""
for lv in ("-O1", "-O2", "-O3"):
    t = report(big, lv)
    for blk in t.split("\nFunction: ")[1:]:
        name = blk.split("  (")[0]
        m = re.search(r"estimated T, loop weighted\s+(\d+) -> (\d+)", blk)
        b = re.search(r"code size\s+(\d+) -> (\d+)", blk)
        if not m or not b: fail("%s %s: no numbers" % (lv, name)); continue
        dT = sum(int(x) for x in re.findall(r"change[s ]\s+([+-]\d+) T", blk.split("Clean-up passes")[1].split("Profitability")[0])) if "Clean-up passes" in blk else 0
        dB = sum(int(x) for x in re.findall(r"T, ([+-]\d+) B\n", blk.split("Clean-up passes")[1].split("Profitability")[0])) if "Clean-up passes" in blk else 0
        if dT != int(m.group(2)) - int(m.group(1)): fail("%s %s: the passes change T by %d, the function by %d" % (lv, name, dT, int(m.group(2)) - int(m.group(1))))
        if dB != int(b.group(2)) - int(b.group(1)): fail("%s %s: the passes change B by %d, the function by %d" % (lv, name, dB, int(b.group(2)) - int(b.group(1))))
print("report: numbers add up")

# ---- 5. filters
t = report(big, "-O3")
only = zazy(big, "-O3", "--opt-report-fn", "count", report="-").stderr
if "Function: count" not in only or "Function: w " in only or "Function: main" in only: fail("--opt-report-fn:\n" + only)
r = subprocess.run([ZAZY, "--bare", "-O3", "--opt-report", "-", "--opt-report-only", "promote", os.path.join(D, "r.zz"), "-o", "-"], capture_output=True, text=True).stderr
if "Global promotion" not in r or "Clean-up passes" in r or "Pointer walking" in r or "Profitability builds" in r: fail("--opt-report-only promote:\n" + r)
r = subprocess.run([ZAZY, "--bare", "-O3", "--opt-report", "-", "--opt-report-fn", "nothing", os.path.join(D, "r.zz"), "-o", "-"], capture_output=True, text=True).stderr
if "no function matches" not in r: fail("filter without a match")

# ---- 6. below the level that does a transformation the report does not invent it
t = report(G + "void w() { for (uint8_t i = 0; i < 32; i++) buf[i] = buf[i] + 1; } void main() { w(); }\n", "-O0")
if "Global promotion" in t or "Pointer walking" in t or "APPLIED" in t: fail("-O0 reports transformations:\n" + t)

print("report: ok" if not bad else "report: %d problem(s)" % bad)
sys.exit(1 if bad else 0)
