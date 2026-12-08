#!/usr/bin/env python3
"""Differential fuzzer for struct pointers in a register: blk->field, blk[n].field, *blk, blk++, blk += n.

  python3 tests/fuzzptr.py [-n programs] [-s seed] [--asm PATH]

The same random program is built twice: `struct B* blk` in RAM and `#pragma reg IY` (fields at offsets below and above 127: (IY+d) and
the fallback), at -O0 and -O3. Everything that ends up in the three structs must be the same in all builds."""
import os, random, subprocess, sys, tempfile, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY, RUN = os.path.join(ROOT, "zazy"), os.path.join(ROOT, "tools", "z80run")
# offsets: a 0, w 1, c 3, x 4, pad 6..124, far 125, m 127, t 128, u 130 (size 131)
STRUCT = "struct B { uint8_t a; uint16_t w; uint8_t c; uint16_t x; uint8_t pad[119]; uint16_t far; uint8_t m; uint16_t t; uint8_t u; };"
F16, F8 = ["w", "x", "far", "t"], ["a", "c", "m", "u"]

def gen(seed):
    r = random.Random(seed)
    out = []
    def fld(base):                                  # base: expression of type struct B* (or struct B lvalue-ish)
        f = r.choice(F16 + F8)
        form = r.choice(["->", "->", "idx", "plus"])
        if form == "->": return "blk->" + f, f in F16
        if form == "idx": return "blk[%d].%s" % (r.randint(0, 1), f), f in F16
        return "(blk + %d)->%s" % (r.randint(0, 1), f), f in F16
    def expr(wide, d=0):
        c = r.random()
        if c < 0.35 or d > 1: return r.choice([str(r.randint(0, 300 if wide else 255)), "acc", "(uint8_t)acc"])
        if c < 0.75:
            lv, w = fld(None)
            return lv if w == wide or wide else "(uint8_t)" + lv
        return "(%s %s %s)" % (expr(wide, d + 1), r.choice(["+", "-", "^", "&", "|"]), expr(wide, d + 1))
    def stmt(depth=0):
        c = r.random()
        lv, w = fld(None)
        if c < 0.30: return "%s = %s;" % (lv, expr(w))
        if c < 0.50: return "%s %s= %s;" % (lv, r.choice(["+", "-", "^", "|", "&"]), expr(w))
        if c < 0.60: return "%s%s;" % (lv, r.choice(["++", "--"]))
        if c < 0.72: return "acc = acc + %s;" % lv
        if c < 0.80: return "acc = %s;" % ("(uint16_t)(" + lv + ")")
        if c < 0.85: return "*(uint8_t*)blk = (uint8_t)%s;" % expr(False)
        if c < 0.90: return "*(uint16_t*)((uint8_t*)blk + 1) = %s;" % expr(True)
        if depth == 0:                              # move the pointer and come back
            inner = " ".join(stmt(1) for _ in range(r.randint(1, 3)))
            return "blk++; %s blk--;" % inner if r.random() < 0.7 else "blk += 1; %s blk -= 1;" % inner
        return "if (%s > %d) { %s }" % (lv, r.randint(0, 200), stmt(1))
    body = [stmt() for _ in range(r.randint(8, 20))]
    return body

def program(body, reg):
    t = []
    t.append("void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }")
    t.append(STRUCT)
    t.append("#pragma reg IY\n" * reg + "struct B* blk;")
    t.append("uint16_t acc;")
    t.append("void main() {")
    t.append("  uint8_t* z = (uint8_t*)0x9000; for (uint16_t i = 0; i < 262; i++) z[i] = (uint8_t)(i * 7 + 3);")
    t.append("  blk = (struct B*)0x9000; acc = 5;")
    t += ["  " + s for s in body]
    t.append("  blk = (struct B*)0x9000;")
    t.append("  for (uint8_t s = 0; s < 2; s++) { show(blk[s].a); show(blk[s].w); show(blk[s].c); show(blk[s].x); show(blk[s].far); show(blk[s].m); show(blk[s].t); show(blk[s].u); show(blk[s].pad[3]); }")
    t.append("  show(acc); show((uint16_t)blk);")
    t.append("}")
    return "\n".join(t) + "\n"

def build(src, work, asm, level, tag):
    z80, binf = os.path.join(work, tag + ".z80"), os.path.join(work, tag + ".bin")
    r = subprocess.run([ZAZY, "--bare", level, "-o", z80, src], capture_output=True, text=True)
    if r.returncode: return "COMPILE " + (r.stdout + r.stderr)[:300]
    r = subprocess.run([asm, tag + ".z80", tag + ".bin", tag + ".sym"], cwd=work, capture_output=True, text=True)
    if r.returncode or not os.path.exists(binf): return "ASM " + (r.stdout + r.stderr)[:300]
    r = subprocess.run([RUN, "-m", "20000000", binf], capture_output=True)
    return (r.returncode, r.stdout.decode("latin1"))

def main():
    a = sys.argv[1:]
    n = int(a[a.index("-n") + 1]) if "-n" in a else 100
    seed0 = int(a[a.index("-s") + 1]) if "-s" in a else 1
    asm = a[a.index("--asm") + 1] if "--asm" in a else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
    work = tempfile.mkdtemp(prefix="zazy-ptr-")
    shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)
    bad = 0
    for seed in range(seed0, seed0 + n):
        body = gen(seed)
        res = {}
        for reg in (0, 1):
            src = os.path.join(work, "p%d.zz" % reg)
            open(src, "w").write(program(body, reg))
            for lv in ("-O0", "-O3"):
                res[(reg, lv)] = build(src, work, asm, lv, "p%d%s" % (reg, lv))
        base = res[(0, "-O0")]
        if not all(isinstance(v, tuple) for v in res.values()) or base[0] != 0 or any(v != base for v in res.values()):
            bad += 1
            keep = "/tmp/zazy-ptr-fail-%d.zz" % seed
            shutil.copy(os.path.join(work, "p1.zz"), keep)
            print("seed %d MISMATCH -> %s   %s" % (seed, keep, {"%d%s" % k: (v if isinstance(v, str) else (v[0], len(v[1]))) for k, v in res.items()}))
    print("fuzzptr: %d programs, %d failed" % (n, bad))
    shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if bad else 0)

main()
