#!/usr/bin/env python3
"""--time-report, and the number of builds the profitability search makes.

  python3 tests/timing.py

  - the report is written to the file / stderr, never to stdout, and the asm is the same with and without it;
  - the entries nest (a child is never longer than its parent, the phases of a build add up to the build);
  - the number of whole-program builds: a program without speculative transformations is built once, one with a single one twice (all and none; the
    program with the winning choice is one of them, so it is not built again), and the search over combinations stays inside a bound."""
import os, re, subprocess, sys, tempfile, glob
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY = os.path.join(ROOT, "zazy")
D = tempfile.mkdtemp(prefix="zazy-tm-")
bad = 0

def fail(msg):
    global bad
    bad += 1
    print("FAIL " + msg)

def compile_(src, *flags):
    p = os.path.join(D, "p.zz"); open(p, "w").write(src)
    return subprocess.run([ZAZY, "--bare", "-O3", *flags, "-o", os.path.join(D, "p.z80"), p], capture_output=True, text=True)

def table(rep):
    t = {}
    for l in rep.split("\n")[2:]:
        m = re.match(r"^(\s+)(.+?)\s+([\d.]+)\s+([\d.]+)%\s+(\d+)\s+([\d.]+)$", l)
        if m: t[(len(m.group(1)) - 2) // 2, m.group(2)] = (float(m.group(3)), int(m.group(5)))
    return t

def builds(src):
    r = compile_(src, "--time-report", "-")
    m = re.search(r"^    build\s+[\d.]+\s+[\d.]+%\s+(\d+)", r.stderr, re.M)
    return int(m.group(1)) if m else 0, r

G = "uint8_t x; uint8_t y; uint16_t w; uint8_t buf[32]; uint8_t buf2[32];\n"
none_ = G + "void main() { x = 1; }\n"
one_ = G + "void f() { for (uint8_t i = 0; i < 16; i++) x += i; }\nvoid main() { f(); }\n"
three = G + "void f() {\n for (uint8_t i = 0; i < 16; i++) buf[i] = i;\n for (uint8_t i = 0; i < 16; i++) { buf[i] = x; x += i; }\n for (uint8_t i = 0; i < 16; i++) { w += i + y; }\n}\nvoid main() { f(); }\n"

n0, _ = builds(none_)
if n0 != 1: fail("a program without speculative transformations is built %d times, not once" % n0)
n1, r = builds(one_)
if n1 != 2: fail("one transformation: %d builds, not 2 (all and none; the winner is one of them)" % n1)
n3, r3 = builds(three)
if not 2 < n3 <= 2 + 4 + 4 * 4: fail("three loops with four transformations: %d builds, out of the bound" % n3)

# the report goes to stderr only, the asm does not change
a = compile_(one_); asm0 = open(os.path.join(D, "p.z80")).read()
b = compile_(one_, "--time-report", "-"); asm1 = open(os.path.join(D, "p.z80")).read()
if asm0 != asm1: fail("the asm differs with --time-report")
if b.stdout or a.stderr: fail("output where there should be none")
f = os.path.join(D, "t.txt"); compile_(one_, "--time-report", f)
if not os.path.exists(f) or "compile" not in open(f).read(): fail("--time-report FILE writes nothing")

# the entries nest: the phases of a build are in the build, a child is not longer than its parent
t = table(r3.stderr)
for need in ("compile", "build", "preprocess", "parse", "semantic", "codegen", "optimiser", "cost model", "value tracking"):
    if not any(k[1] == need for k in t): fail("no entry for %s" % need)
bt = [v for k, v in t.items() if k[1] == "build"][0][0]
ph = sum(v[0] for k, v in t.items() if k[0] == 2 and k[1] in ("preprocess", "parse", "semantic", "codegen"))
if ph > bt * 1.001: fail("the phases (%.3f ms) are longer than the build (%.3f ms)" % (ph, bt))
if t[(1, "build")][1] != n3: fail("the build count in the report (%d) is not the number of builds (%d)" % (t[(1, "build")][1], n3))
print("timing: ok" if not bad else "timing: %d problem(s)" % bad)
sys.exit(1 if bad else 0)
