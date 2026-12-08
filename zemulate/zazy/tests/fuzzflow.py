#!/usr/bin/env python3
"""Differential fuzzer for the optimiser.

  python3 tests/fuzzflow.py [-n programs] [-s seed] [--reg] [--asm PATH]

  --reg also keeps some globals in registers (`#pragma reg`: by seed IY / IYL+IYH / IY for h0 / g0+g1 / the pointer p, then the same in the shadow bank BC' / C'+H' / DE');
        the output must be that of the same program compiled with every global in RAM (-O0).

Random programs with loops, if / else, switch, break / continue, function calls, arrays, pointers, 8 / 16 bit
globals and locals. No model is needed: every program is compiled at -O0, -O1, -O2 and -O3, executed on tools/z80run
and the printed state must be identical. Loops are bounded by construction (each loop owns its counter).
"""
import os, random, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY, RUN = os.path.join(ROOT, "zazy"), os.path.join(ROOT, "tools", "z80run")

class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.depth = 0
        self.loopvars = 0
        self.lines = []
        self.nfun = self.r.randint(1, 3)
        self.u8 = ["g0", "g1", "g2"]
        self.u16 = ["h0", "h1"]
        self.s16 = ["s0"]
        self.loc8, self.loc16 = [], []
        self.loopOpen = 0

    def pick(self, l): return self.r.choice(l)

    def vars8(self): return self.u8 + self.loc8
    def vars16(self): return self.u16 + self.s16 + self.loc16

    def num(self, bits=8):
        return str(self.r.choice([0, 1, 2, 3, 5, 7, 8, 15, 16, 31, 100, 127, 128, 200, 255] if bits == 8 else [0, 1, 2, 255, 256, 1000, 4096, 12345, 32767, 40000, 65535]))

    def e8(self, d=0):
        r = self.r
        if d > 2 or r.random() < 0.3:
            c = r.random()
            if c < 0.45: return self.pick(self.vars8())
            if c < 0.7: return self.num()
            if c < 0.85: return "arr[%d]" % r.randint(0, 3)
            return "(uint8_t)%s" % self.pick(self.vars16())
        op = r.choice(["+", "-", "&", "|", "^", "+", "-"])
        a, b = self.e8(d + 1), self.e8(d + 1)
        c = r.random()
        if c < 0.12: return "(%s >> %d)" % (a, r.randint(1, 7))
        if c < 0.2: return "(%s << %d)" % (a, r.randint(1, 7))
        if c < 0.28 and self.nfun: return "f%d(%s)" % (r.randrange(self.nfun), a)
        if c < 0.34: return "arr[%s & 3]" % a
        if c < 0.4: return "(uint8_t)(%s)" % self.cmp(d + 1)
        return "(%s %s %s)" % (a, op, b)

    def e16(self, d=0):
        r = self.r
        if d > 2 or r.random() < 0.3:
            c = r.random()
            if c < 0.45: return self.pick(self.vars16())
            if c < 0.65: return self.num(16)
            return "(uint16_t)%s" % self.pick(self.vars8())
        a, b = self.e16(d + 1), self.e16(d + 1)
        c = r.random()
        if c < 0.1: return "(%s >> %d)" % (a, r.randint(1, 12))
        if c < 0.18: return "(%s << %d)" % (a, r.randint(1, 5))
        if c < 0.24: return "(uint16_t)(%s * %s)" % (self.e8(d + 1), self.e8(d + 1))
        return "(%s %s %s)" % (a, r.choice(["+", "-", "&", "|", "^"]), b)

    def cmp(self, d=0):
        r = self.r
        op = r.choice(["<", ">", "<=", ">=", "==", "!="])
        if r.random() < 0.5: return "%s %s %s" % (self.e8(d + 1), op, self.e8(d + 1))
        return "(uint16_t)%s %s (uint16_t)%s" % (self.e16(d + 1), op, self.e16(d + 1))

    def cond(self):
        r = self.r
        c = self.cmp()
        k = r.random()
        if k < 0.2: return "%s && %s" % (c, self.cmp())
        if k < 0.35: return "%s || %s" % (c, self.cmp())
        if k < 0.42: return "!(%s)" % c
        if k < 0.5: return self.pick(self.vars8())
        return c

    def emit(self, s): self.lines.append("  " * (self.depth + 1) + s)

    def stmt(self):
        r = self.r
        c = r.random()
        if self.depth >= 3: c = c * 0.6
        if c < 0.18:
            v = self.pick(self.vars8()); self.emit("%s = %s;" % (v, self.e8()))
        elif c < 0.3:
            v = self.pick(self.vars16()); self.emit("%s = %s;" % (v, self.e16()))
        elif c < 0.38:
            v = self.pick(self.vars8()); self.emit("%s %s %s;" % (v, r.choice(["+=", "-=", "^=", "|=", "&="]), self.e8(1)))
        elif c < 0.42:
            v = self.pick(self.vars8()); self.emit("%s%s;" % (v, r.choice(["++", "--"])))
        elif c < 0.46:
            v = self.pick(self.vars16()); self.emit("%s%s;" % (v, r.choice(["++", "--"])))
        elif c < 0.5:
            self.emit("arr[%s & 3] = %s;" % (self.e8(1), self.e8()))
        elif c < 0.54:
            self.emit("*p = %s;" % self.e8(1))
        elif c < 0.6:
            self.emit("show(%s);" % self.pick(self.vars8() + self.vars16()))
        elif c < 0.72:
            self.emit("if (%s) {" % self.cond()); self.block();
            if r.random() < 0.5:
                self.emit("} else {"); self.block()
            self.emit("}")
        elif c < 0.82 and self.depth < 3:
            lv = "i%d" % self.loopvars; self.loopvars += 1
            self.loc8.append(lv) if False else None
            n = r.randint(1, 6)
            self.emit("for (%s = 0; %s < %d; %s++) {" % (lv, lv, n, lv)); self.loopOpen += 1
            self.block(); self.loopOpen -= 1
            self.emit("}")
        elif c < 0.88 and self.depth < 3:
            lv = "i%d" % self.loopvars; self.loopvars += 1
            self.emit("%s = %d;" % (lv, r.randint(1, 5)))
            self.emit("while (%s) {" % lv); self.loopOpen += 1
            self.depth += 1; self.emit("%s--;" % lv); self.depth -= 1
            self.block(); self.loopOpen -= 1
            self.emit("}")
        elif c < 0.91 and self.depth < 3:
            lv = "i%d" % self.loopvars; self.loopvars += 1
            self.emit("%s = 0;" % lv)
            self.emit("do {"); self.loopOpen += 1
            self.depth += 1; self.emit("%s++;" % lv); self.depth -= 1
            self.block(); self.loopOpen -= 1
            self.emit("} while (%s < %d);" % (lv, r.randint(1, 5)))
        elif c < 0.95 and self.depth < 3:
            big = r.random() < 0.5                                   # a dense switch: becomes a jump table at -O3
            self.emit("switch (%s & %d) {" % (self.e8(1), 15 if big else 3))
            for k in (sorted(r.sample(range(16), r.randint(9, 13))) if big else range(r.randint(1, 3))):
                self.emit("case %d:" % k)
                if big: self.depth += 1; self.stmt(); self.depth -= 1
                else: self.block()
                if not big or r.random() < 0.8: self.emit("  break;")
            self.emit("default:"); self.block(); self.emit("}")
        elif c < 0.98 and self.loopOpen:
            self.emit("if (%s) %s;" % (self.cond(), r.choice(["break", "continue"])))
        else:
            self.emit("show(f%d(%s));" % (r.randrange(self.nfun), self.e8(1))) if self.nfun else self.emit("g0++;")

    def block(self):
        self.depth += 1
        for _ in range(self.r.randint(1, 3)): self.stmt()
        self.depth -= 1

    def program(self):
        r = self.r
        body_start = len(self.lines)
        self.depth = 0
        for _ in range(r.randint(4, 9)): self.stmt()
        body = self.lines[body_start:]
        loops = ["uint8_t i%d;" % k for k in range(self.loopvars)]
        out = []
        out.append("void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }")
        out.append("uint8_t g0; uint8_t g1; uint8_t g2; uint16_t h0; uint16_t h1; int16_t s0; uint8_t arr[4]; uint8_t* p;")
        for k in range(self.nfun):
            ex = r.choice(["x + %d" % r.randint(1, 9), "x ^ %d" % r.randint(1, 255), "(x << 1) | 1", "x & 0x7F", "g%d + x" % r.randint(0, 2)])
            if r.random() < 0.5:
                out.append("uint8_t f%d(uint8_t x) { if (x > %d) return %s; return x - %d; }" % (k, r.randint(5, 200), ex, r.randint(0, 9)))
            else:
                out.append("uint8_t f%d(uint8_t x) { uint8_t t = x; for (uint8_t q = 0; q < %d; q++) t += q; return t ^ %d; }" % (k, r.randint(1, 4), r.randint(0, 255)))
        out.append("void main() {")
        out += ["  " + l for l in loops]
        out.append("  p = &arr[1];")
        out.append("  g0 = %d; g1 = %d; g2 = %d; h0 = %d; h1 = %d; s0 = %d; arr[0] = 1; arr[1] = 2; arr[2] = 3; arr[3] = 4;" % (
            r.randint(0, 255), r.randint(0, 255), r.randint(0, 255), r.randint(0, 65535), r.randint(0, 65535), r.randint(-3000, 3000)))
        out += body
        for v in ["g0", "g1", "g2", "h0", "h1", "s0", "arr[0]", "arr[1]", "arr[2]", "arr[3]"]: out.append("  show(%s);" % v)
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
    work = tempfile.mkdtemp(prefix="zazy-flow-")
    shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)
    bad = 0
    for seed in range(seed0, seed0 + n):
        src = os.path.join(work, "p.zz")
        text = Gen(seed).program()
        ref = None
        if "--reg" in a:
            open(src, "w").write(text)
            ref = build(src, work, asm, "-O0", "pref")                       # every global in RAM
            mode = seed % 6
            if mode == 0: text = text.replace("uint16_t h0;", "\n#pragma reg IY\nuint16_t h0;\n", 1)
            elif mode == 1: text = text.replace("uint8_t g0;", "\n#pragma reg IYL\nuint8_t g0;\n", 1).replace("uint8_t g1;", "\n#pragma reg IYH\nuint8_t g1;\n", 1)
            elif mode == 2: text = text.replace("uint8_t* p;", "\n#pragma reg IY\nuint8_t* p;\n", 1)
            elif mode == 3: text = text.replace("uint16_t h0;", "\n#pragma reg BC'\nuint16_t h0;\n", 1)           # the shadow bank
            elif mode == 4: text = text.replace("uint8_t g0;", "\n#pragma reg C'\nuint8_t g0;\n", 1).replace("uint8_t g1;", "\n#pragma reg H'\nuint8_t g1;\n", 1)
            else: text = text.replace("uint8_t* p;", "\n#pragma reg DE'\nuint8_t* p;\n", 1)
        open(src, "w").write(text)
        res = {lv: build(src, work, asm, lv, "p" + lv) for lv in ("-O0", "-O1", "-O2", "-O3")}
        base = ref if ref is not None else res["-O0"]
        ok = all(isinstance(r, tuple) for r in res.values()) and base[0] == 0 and all(res[lv] == base for lv in res)
        if not ok:
            bad += 1
            keep = "/tmp/zazy-flow-fail-%d.zz" % seed
            shutil.copy(src, keep)
            print("seed %d MISMATCH -> %s   %s" % (seed, keep, {k: (v if isinstance(v, str) else (v[0], len(v[1]))) for k, v in res.items()}))
    print("fuzzflow: %d programs, %d failed" % (n, bad))
    shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if bad else 0)

main()
