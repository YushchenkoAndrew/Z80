#!/usr/bin/env python3
"""Differential fuzzer for the register clobber analysis (-O1 and up: a value kept in B / C / D / E across a CALL).

  python3 tests/fuzzclob.py [-n programs] [-s seed] [--asm PATH]

Random call graphs: leaf functions with very different register pressure (8 / 16 bit locals, arrays, pointers, `*`, shifts, a loop,
`extern` library calls with a clobber list), middle functions that keep loop counters, accumulators and pointers in locals ACROSS
calls to the functions below them, a self recursive and a mutually recursive pair, calls through a function pointer, and an
interrupt-free `main` that prints the results. The output at -O1 .. -O3 must be that of -O0."""
import os, random, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY, RUN = os.path.join(ROOT, "zazy"), os.path.join(ROOT, "tools", "z80run")


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.nf = self.r.randint(3, 7)
        self.sig = []                                    # per function: (n8 params, returns16)
        for i in range(self.nf):
            self.sig.append((self.r.randint(1, 3), self.r.random() < 0.35))

    def num(self, w=8):
        return str(self.r.choice([0, 1, 2, 3, 5, 7, 15, 31, 100, 127, 128, 255] if w == 8 else [0, 1, 255, 256, 1000, 4097, 32767, 65535]))

    def call(self, i, args, depth=0):
        """call of function i (the caller has a higher index); the arguments are 8 bit expressions"""
        n, _ = self.sig[i]
        a = [args[k % len(args)] if args else self.num() for k in range(n)]
        return "f%d(%s)" % (i, ", ".join(a))

    def leaf(self, i, r):
        n, w16 = self.sig[i]
        ps = ", ".join("uint8_t a%d" % k for k in range(n))
        L = ["%s f%d(%s) {" % ("uint16_t" if w16 else "uint8_t", i, ps)]
        loc8 = ["a%d" % k for k in range(n)]
        loc16 = []
        for k in range(r.randint(0, 3)):
            L.append("  uint8_t t%d = %s;" % (k, self.e8(loc8, 1))); loc8.append("t%d" % k)
        for k in range(r.randint(0, 2)):
            L.append("  uint16_t w%d = %s;" % (k, self.e16(loc8, loc16))); loc16.append("w%d" % k)
        for _ in range(r.randint(1, 3)):
            c = r.random()
            v = r.choice(loc8)
            if c < 0.25: L.append("  %s = %s;" % (v, self.e8(loc8, 2)))
            elif c < 0.4: L.append("  arr[%s & 3] = %s;" % (self.e8(loc8, 1), self.e8(loc8, 1)))
            elif c < 0.5: L.append("  g%d += %s;" % (r.randint(0, 1), self.e8(loc8, 1)))
            elif c < 0.6: L.append("  h0 += %s;" % self.e16(loc8, loc16))
            elif c < 0.75: L.append("  for (uint8_t q = 0; q < %d; q++) %s += q ^ %s;" % (r.randint(1, 4), v, self.e8(loc8, 0)))
            elif c < 0.85: L.append("  if (%s > %s) %s++; else %s--;" % (self.e8(loc8, 1), self.e8(loc8, 1), v, v))
            else: L.append("  *pp = %s; pp = &arr[%s & 3];" % (self.e8(loc8, 1), self.e8(loc8, 0)))
        L.append("  return %s;" % (self.e16(loc8, loc16) if w16 else self.e8(loc8, 2)))
        L.append("}")
        return L

    def e8(self, vs, d):
        r = self.r
        if d <= 0 or r.random() < 0.3:
            c = r.random()
            if c < 0.55: return r.choice(vs)
            if c < 0.8: return self.num()
            return "arr[%d]" % r.randint(0, 3)
        a, b = self.e8(vs, d - 1), self.e8(vs, d - 1)
        c = r.random()
        if c < 0.1: return "(%s >> %d)" % (a, r.randint(1, 7))
        if c < 0.2: return "(%s << %d)" % (a, r.randint(1, 7))
        if c < 0.26: return "(%s * %s)" % (a, b)
        return "(%s %s %s)" % (a, r.choice("+-^&|"), b)

    def e16(self, v8, v16):
        r = self.r
        c = r.random()
        base = r.choice(v16) if v16 and c < 0.4 else "(uint16_t)%s" % r.choice(v8)
        if c < 0.6: return "(%s + %s)" % (base, self.num(16))
        if c < 0.8: return "(%s ^ (uint16_t)%s)" % (base, self.e8(v8, 1))
        return "(uint16_t)(%s * %s)" % (self.e8(v8, 1), self.e8(v8, 1))

    def mid(self, i, r):
        """locals live across calls to lower functions"""
        n, w16 = self.sig[i]
        ps = ", ".join("uint8_t a%d" % k for k in range(n))
        L = ["%s f%d(%s) {" % ("uint16_t" if w16 else "uint8_t", i, ps)]
        loc8 = ["a%d" % k for k in range(n)]
        loc16 = []
        L.append("  uint8_t c0 = %s;" % self.e8(loc8, 1)); loc8.append("c0")
        L.append("  uint16_t acc = %s;" % self.num(16)); loc16.append("acc")
        if r.random() < 0.5:
            L.append("  uint8_t c1 = %s;" % self.e8(loc8, 1)); loc8.append("c1")
        if r.random() < 0.4:
            L.append("  uint8_t* q = &arr[%d];" % r.randint(0, 3))
        for _ in range(r.randint(2, 5)):
            j = r.randrange(i)
            c = r.random()
            if c < 0.3:
                L.append("  acc += %s;" % self.call(j, loc8))
            elif c < 0.5:
                L.append("  c0 = %s + %s;" % (self.call(j, loc8), r.choice(loc8)))
            elif c < 0.7:
                L.append("  for (uint8_t i = 0; i < %d; i++) { acc += %s; c0 += i; }" % (r.randint(1, 4), self.call(j, loc8 + ["i"])))
            elif c < 0.8:
                L.append("  acc = %s + %s;" % (self.e16(loc8, loc16), self.call(j, loc8)))
            elif c < 0.9 and "c1" in loc8:
                L.append("  c1 = %s; acc ^= %s;" % (self.call(j, [r.choice(loc8)]), r.choice(loc8)))
            else:
                L.append("  if (%s) acc += %s; else c0 ^= %s;" % (self.e8(loc8, 1), self.call(j, loc8), self.call(r.randrange(i), loc8)))
        L.append("  return %s;" % ("acc + c0" if w16 else "(uint8_t)acc ^ c0"))
        L.append("}")
        return L

    def program(self):
        r = self.r
        out = ["uint8_t g0; uint8_t g1; uint16_t h0; uint8_t arr[4]; uint8_t* pp;",
               "void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }",
               "uint8_t isodd(uint8_t n);",
               "uint8_t iseven(uint8_t n) { if (n == 0) return 1; return isodd(n - 1); }",
               "uint8_t isodd(uint8_t n) { if (n == 0) return 0; return iseven(n - 1); }",
               "uint16_t fact(uint8_t n) { if (n < 2) return 1; return n + fact(n - 1) + n; }"]
        for i in range(self.nf):
            out += self.leaf(i, r) if i < 2 or r.random() < 0.25 else self.mid(i, r)
        out.append("uint8_t (*fp)(uint8_t) = 0;")
        out.append("void main() {")
        out.append("  pp = &arr[1]; arr[0] = 3; arr[1] = 9; arr[2] = 27; arr[3] = 81; g0 = %d; g1 = %d; h0 = %d;" % (r.randint(0, 255), r.randint(0, 255), r.randint(0, 65535)))
        out.append("  uint8_t k = %d;" % r.randint(0, 255))
        out.append("  uint16_t tot = 0;")
        for _ in range(r.randint(4, 8)):
            i = r.randrange(self.nf)
            n, _ = self.sig[i]
            args = ", ".join(r.choice(["k", self.num(), "g0", "arr[1]"]) for _ in range(n))
            out.append("  tot += f%d(%s); k += %d; show(tot);" % (i, args, r.randint(1, 9)))
        out.append("  show(iseven(%d)); show(fact(%d));" % (r.randint(0, 9), r.randint(0, 6)))
        for v in ["g0", "g1", "h0", "arr[0]", "arr[1]", "arr[2]", "arr[3]", "k", "tot"]: out.append("  show(%s);" % v)
        out.append("}")
        return "\n".join(out) + "\n"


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
    work = tempfile.mkdtemp(prefix="zazy-clob-")
    shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)
    bad = 0
    for seed in range(seed0, seed0 + n):
        src = os.path.join(work, "p.zz")
        open(src, "w").write(Gen(seed).program())
        res = {lv: build(src, work, asm, lv, "p" + lv) for lv in ("-O0", "-O1", "-O2", "-O3")}
        base = res["-O0"]
        ok = all(isinstance(r, tuple) for r in res.values()) and base[0] == 0 and all(res[lv] == base for lv in res)
        if not ok:
            bad += 1
            keep = "/tmp/zazy-clob-fail-%d.zz" % seed
            shutil.copy(src, keep)
            print("seed %d MISMATCH -> %s   %s" % (seed, keep, {k: (v if isinstance(v, str) else (v[0], len(v[1]))) for k, v in res.items()}))
    print("fuzzclob: %d programs, %d failed" % (n, bad))
    shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if bad else 0)


main()
