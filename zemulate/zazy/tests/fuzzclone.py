#!/usr/bin/env python3
"""Differential fuzzer for the copies of functions for constant arguments (-O3): random functions of 1..3 parameters (8 / 16 bit) whose bodies
branch, loop and switch on them, called with constants, variables and mixes from loops; the output at -O0 .. -O3 must be identical.

  python3 tests/fuzzclone.py [-n programs] [-s seed] [--asm PATH]"""
import os, random, subprocess, sys, tempfile, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY, RUN = os.path.join(ROOT, "zazy"), os.path.join(ROOT, "tools", "z80run")
a = sys.argv[1:]
N = int(a[a.index("-n") + 1]) if "-n" in a else 40
SEED = int(a[a.index("-s") + 1]) if "-s" in a else 1
ASM = a[a.index("--asm") + 1] if "--asm" in a else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
SHOW = "void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }\n"

def gen(seed):
    r = random.Random(seed)
    out = [SHOW, "uint16_t acc;\nuint8_t b8;\n"]
    funcs = []
    for k in range(r.randint(2, 4)):
        pt = [r.choice(["uint8_t", "uint16_t"]) for _ in range(r.randint(1, 3))]
        rt = r.choice(["void", "uint8_t", "uint16_t"])
        ps = ["p%d" % i for i in range(len(pt))]
        sig = "%s f%d(%s)" % (rt, k, ", ".join("%s %s" % (t, n) for t, n in zip(pt, ps)))
        def val(): return r.choice([r.choice(ps), "(%s %s %d)" % (r.choice(ps), r.choice(["+", "^", "&", "|", "-"]), r.randint(0, 300)), str(r.randint(0, 600))])
        body = []
        for _ in range(r.randint(1, 3)):
            t = r.random()
            if t < 0.35: body.append("if (%s %s %d) acc += %s; else acc ^= %s;" % (r.choice(ps), r.choice(["==", "!=", "<", ">", "<=", ">="]), r.randint(0, 300), val(), val()))
            elif t < 0.55: body.append("for (uint8_t i = 0; i < (uint8_t)(%s & 7); i++) acc += i + %s;" % (r.choice(ps), val()))
            elif t < 0.7: body.append("switch ((uint8_t)%s) { case 0: acc += 1; break; case 1: acc += %s; break; case 2: acc ^= 77; break; case 3: acc += 5; break; default: acc += 2; }" % (r.choice(ps), val()))
            elif t < 0.85: body.append("b8 += (uint8_t)(%s << %d);" % (r.choice(ps), r.randint(0, 3)))
            else: body.append("acc += %s * %d;" % (r.choice(ps), r.randint(0, 9)))
        if rt != "void": body.append("return %s;" % val())
        out.append("%s { %s }\n" % (sig, " ".join(body)))
        funcs.append((k, pt, rt))
    main = ["void main() {"]
    main.append("  uint8_t x = %d; uint16_t y = %d;" % (r.randint(0, 255), r.randint(0, 5000)))
    main.append("  for (uint8_t i = 0; i < %d; i++) {" % r.randint(3, 12))
    for _ in range(r.randint(3, 8)):
        k, pt, rt = r.choice(funcs)
        args = []
        for t in pt:
            c = r.random()
            if c < 0.55: args.append(str(r.randint(0, 255 if t == "uint8_t" else 600)))
            elif c < 0.75: args.append("i")
            elif c < 0.9: args.append("x" if t == "uint8_t" else "y")
            else: args.append("(%s)(i + %d)" % (t, r.randint(0, 9)))
        call = "f%d(%s)" % (k, ", ".join(args))
        main.append("    %s" % (call + ";" if rt == "void" else "y += %s;" % call))
        main.append("    x += %d; y ^= x;" % r.randint(1, 9))
    main.append("  }")
    main.append("  show(acc); show(b8); show(y); show(x);")
    main.append("}")
    out.append("\n".join(main) + "\n")
    return "".join(out)

D = tempfile.mkdtemp(prefix="zazy-fcl-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), D, dirs_exist_ok=True)
bad = copies = 0
def build(src, lvl):
    open(D + "/r.zz", "w").write(src)
    r = subprocess.run([ZAZY, "--bare", "--no-comments", lvl, "-o", D + "/r.z80", D + "/r.zz"], capture_output=True, text=True)
    if r.returncode: return None, r.stderr[:300], ""
    s = subprocess.run([ASM, "r.z80", "r.bin", "r.sym"], cwd=D, capture_output=True, text=True)
    if s.returncode: return None, "assembler: " + (s.stdout + s.stderr)[-300:], ""
    o = subprocess.run([RUN, D + "/r.bin"], capture_output=True, text=True)
    return o.stdout, "", open(D + "/r.z80").read()
for n in range(N):
    seed = SEED * 100000 + n
    src = gen(seed)
    ref, err, _ = build(src, "-O0")
    if ref is None: bad += 1; print("seed %d: -O0 failed: %s" % (seed, err)); continue
    for lvl in ("-O1", "-O2", "-O3"):
        out, err, asm = build(src, lvl)
        if lvl == "-O3" and out is not None and "_c1:" in asm: copies += 1
        if out != ref:
            bad += 1; print("seed %d %s: %r vs %r %s" % (seed, lvl, out, ref, err)); open("/tmp/fuzzclone_%d.zz" % seed, "w").write(src); break
shutil.rmtree(D, ignore_errors=True)
print("fuzzclone: %d programs, %d with copies, %s" % (N, copies, "%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
