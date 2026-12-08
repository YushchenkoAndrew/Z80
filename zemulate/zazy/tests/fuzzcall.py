#!/usr/bin/env python3
"""Differential fuzzer for the calling convention: functions with 0..3 parameters of 8 / 16 bits and 8 / 16 bit results,
called with constants, globals, locals and other calls (nested, as arguments and in expressions); the results are compared with a
Python model at -O0 .. -O3.

  python3 tests/fuzzcall.py [-n programs] [-s seed] [--asm PATH]"""
import os, random, subprocess, sys, tempfile, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY, RUN = os.path.join(ROOT, "zazy"), os.path.join(ROOT, "tools", "z80run")
OPS = ["+", "-", "^", "&", "|", "*"]
M = {"uint8_t": 0xFF, "uint16_t": 0xFFFF}

def ap(op, a, b):
    return {"+": a + b, "-": a - b, "^": a ^ b, "&": a & b, "|": a | b, "*": a * b}[op] & 0xFFFF

class G:
    def __init__(self, seed):
        self.r = random.Random(seed)
        r = self.r
        self.funcs = []          # (name, [ptypes], rtype, expr template pieces)
        for i in range(r.randint(3, 6)):
            k = r.randint(0, 3)
            pt = [r.choice(["uint8_t", "uint16_t"]) for _ in range(k)]
            rt = r.choice(["uint8_t", "uint16_t"])
            # body: left fold over the params: acc = (uint16_t)p0; acc = acc OP (uint16_t)p1 ...; then a constant step
            ops = [r.choice(OPS) for _ in range(k)]
            c = r.randint(0, 300)
            cop = r.choice(OPS[:3])
            sub = None
            if i > 0 and r.random() < 0.6:                       # an inner call: fj(arg, ...), each arg is a parameter or a constant
                j = r.randrange(i)
                sub = (j, [(("p", r.randrange(k)) if k and r.random() < 0.7 else ("c", r.randint(0, 255))) for _ in self.funcs[j][1]])
            self.funcs.append(("f%d" % i, pt, rt, ops, c, cop, sub))
        self.gl = {"g8": ("uint8_t", r.randint(0, 255)), "g16": ("uint16_t", r.randint(0, 65535))}

    def fdef(self, f):
        name, pt, rt, ops, c, cop, sub = f
        ps = ", ".join("%s p%d" % (t, i) for i, t in enumerate(pt))
        e = "(uint16_t)%d" % c
        pre = ""
        if sub:
            j, srcs = sub
            args = ", ".join("(%s)%s" % (self.funcs[j][1][n], ("p%d" % a[1]) if a[0] == "p" else str(a[1])) for n, a in enumerate(srcs))
            pre = "uint16_t t = (uint16_t)%s(%s); " % (self.funcs[j][0], args)
            e = "(uint16_t)t"
        for i in range(len(pt)): e = "(%s %s (uint16_t)p%d)" % (e, ops[i], i)
        e = "(%s %s %d)" % (e, cop, c % 7 + 1)
        return "%s %s(%s) { %sreturn (%s)(%s); }" % (rt, name, ps, pre, rt, e)

    def fmodel(self, f, args):
        name, pt, rt, ops, c, cop, sub = f
        v = c & 0xFFFF
        if sub:
            j, srcs = sub
            v = self.fmodel(self.funcs[j], [(args[a[1]] if a[0] == "p" else a[1]) & M[self.funcs[j][1][n]] for n, a in enumerate(srcs)])
        for i in range(len(pt)): v = ap(ops[i], v, args[i])
        v = ap(cop, v, c % 7 + 1)
        return v & M[rt]

    def arg(self, want, depth, env):
        """returns (text, value) of an argument of type `want`"""
        r = self.r
        c = r.random()
        if depth >= 2 or c < 0.35:
            k = r.choice(["const", "global", "local"])
            if k == "const":
                v = r.randint(0, 255 if want == "uint8_t" else 65535)
                return "%d" % v if want == "uint8_t" else "%d" % v, v
            if k == "global":
                n = r.choice(list(self.gl)); t, v = self.gl[n]
                return "(%s)%s" % (want, n), v & M[want]
            if env:
                n = r.choice(list(env)); t, v = env[n]
                return "(%s)%s" % (want, n), v & M[want]
            return "7", 7
        t, v = self.call(depth + 1, env)
        return "(%s)(%s)" % (want, t), v & M[want]

    def call(self, depth, env):
        f = self.r.choice(self.funcs)
        name, pt, rt, ops, c, cop, sub = f
        parts = [self.arg(t, depth, env) for t in pt]
        text = "%s(%s)" % (name, ", ".join(p[0] for p in parts))
        return text, self.fmodel(f, [p[1] for p in parts])

    def program(self):
        r = self.r
        out = ["void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }"]
        for n, (t, v) in self.gl.items(): out.append("%s %s = %d;" % (t, n, v))
        for f in self.funcs: out.append(self.fdef(f))
        out.append("void main() {")
        env, exp = {}, []
        for s in range(r.randint(4, 9)):
            c = r.random()
            if c < 0.4:
                t, v = self.call(0, env)
                ty = r.choice(["uint8_t", "uint16_t"]); nm = "l%d" % s
                out.append("  %s %s = (%s)(%s);" % (ty, nm, ty, t)); env[nm] = (ty, v & M[ty])
            elif c < 0.7:
                t, v = self.call(0, env)
                out.append("  show((uint16_t)(%s));" % t); exp.append(v & 0xFFFF)
            elif c < 0.85:                       # a call in an expression
                t1, v1 = self.call(1, env); t2, v2 = self.call(1, env)
                op = r.choice(OPS)
                out.append("  show((uint16_t)(%s) %s (uint16_t)(%s));" % (t1, op, t2)); exp.append(ap(op, v1 & 0xFFFF, v2 & 0xFFFF))
            else:                                # assignment to a global: the next calls see it
                t, v = self.call(0, env)
                n = r.choice(list(self.gl)); ty = self.gl[n][0]
                out.append("  %s = (%s)(%s);" % (n, ty, t)); self.gl[n] = (ty, v & M[ty])
                # globals are read at the call site: the model used the value at generation time, which is the program order
        for n in env: out.append("  show(%s);" % n); exp.append(env[n][1])
        out.append("  show(g8); show(g16);"); exp += [self.gl["g8"][1], self.gl["g16"][1]]
        out.append("}")
        return "\n".join(out) + "\n", "".join("%04X\n" % e for e in exp)

def build(src, work, asm, level, tag):
    z80, binf = os.path.join(work, tag + ".z80"), os.path.join(work, tag + ".bin")
    r = subprocess.run([ZAZY, "--bare", level, "-o", z80, src], capture_output=True, text=True)
    if r.returncode: return "COMPILE " + (r.stdout + r.stderr)[:400]
    r = subprocess.run([asm, tag + ".z80", tag + ".bin", tag + ".sym"], cwd=work, capture_output=True, text=True)
    if r.returncode or not os.path.exists(binf): return "ASM " + (r.stdout + r.stderr)[:300]
    r = subprocess.run([RUN, "-m", "20000000", binf], capture_output=True)
    return r.stdout.decode("latin1") if r.returncode == 0 else "RUN%d" % r.returncode

def main():
    a = sys.argv[1:]
    n = int(a[a.index("-n") + 1]) if "-n" in a else 100
    seed0 = int(a[a.index("-s") + 1]) if "-s" in a else 1
    asm = a[a.index("--asm") + 1] if "--asm" in a else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
    work = tempfile.mkdtemp(prefix="zazy-call-")
    shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)
    bad = 0
    for seed in range(seed0, seed0 + n):
        text, exp = G(seed).program()
        src = os.path.join(work, "c.zz"); open(src, "w").write(text)
        for lv in ("-O0", "-O1", "-O2", "-O3"):
            got = build(src, work, asm, lv, "c" + lv)
            if got != exp:
                bad += 1
                keep = "/tmp/zazy-call-fail-%d.zz" % seed; shutil.copy(src, keep)
                print("seed %d %s MISMATCH -> %s   %s" % (seed, lv, keep, got[:60].replace("\n", " ")))
                break
    print("fuzzcall: %d programs, %d failed" % (n, bad))
    shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if bad else 0)

main()
