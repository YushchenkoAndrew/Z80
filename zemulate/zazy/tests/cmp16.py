#!/usr/bin/env python3
"""16 bit comparisons against constants, over ALL 65536 values of x: unsigned and signed, every operator, the constant on either side,
in an `if` (x in a register pair) and as a function result (x in HL). The count, the sum and the xor of the x for which the comparison is true
are compared with a reference computed here. Run at -O0 .. -O3.   usage: tests/cmp16.py [-v]"""
import os, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
D = tempfile.mkdtemp(prefix="zazy-c16-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), D, dirs_exist_ok=True)
SHOW = "void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }\n"
OPS = ["<", "<=", ">", ">=", "==", "!="]
PY = {"<": lambda a, b: a < b, "<=": lambda a, b: a <= b, ">": lambda a, b: a > b, ">=": lambda a, b: a >= b, "==": lambda a, b: a == b, "!=": lambda a, b: a != b}
KU = [0, 1, 2, 127, 128, 255, 256, 257, 300, 1000, 0x7FFE, 0x7FFF, 0x8000, 0x8001, 0xFFFE, 0xFFFF]
KS = [0, 1, 2, 127, 128, 255, 256, 300, 1000, 0x7FFF, -1, -2, -128, -129, -256, -1000, -32768]
bad = 0
verbose = "-v" in sys.argv

def run(src, lvl):
    open(D + "/c.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", lvl, "-o", D + "/c.z80", D + "/c.zz"], capture_output=True, text=True)
    if r.returncode: return None, r.stderr[:300]
    subprocess.run([ASM, "c.z80", "c.bin", "c.sym"], cwd=D, check=True, capture_output=True)
    o = subprocess.run([os.path.join(ROOT, "tools", "z80run"), "-m", "4000000000", D + "/c.bin"], capture_output=True, text=True)
    return o.stdout, ""

def expected(ty, form, op, K):
    cnt = s = x_ = 0
    for u in range(65536):
        x = u - 65536 if ty == "int16_t" and u >= 32768 else u
        if (PY[op](x, K) if form == 0 else PY[op](K, x)):
            cnt += 1; s = (s + u) & 0xFFFF; x_ ^= u
    return "%04X\n%04X\n%04X\n" % (cnt & 0xFFFF, s, x_)

for ty, Ks in (("uint16_t", KU), ("int16_t", KS)):
    for K in Ks:
        kt = ("%d" % K) if K >= 0 else "(%d)" % K
        if ty == "uint16_t" and K > 0x7FFF: kt = "%d" % K
        body = ""; ref = ""
        n = 0
        for form in (0, 1):
            for op in OPS:
                e = ("x %s %s" % (op, kt)) if form == 0 else ("%s %s x" % (kt, op))
                body += "uint8_t f%d(%s x) { return %s; }\n" % (n, ty, e)
                n += 1
        main = "void main() {\n  %s x;\n  uint16_t cnt; uint16_t sum; uint16_t xr;\n" % ty
        n = 0
        for form in (0, 1):
            for op in OPS:
                e = ("x %s %s" % (op, kt)) if form == 0 else ("%s %s x" % (kt, op))
                for ctx in (0, 1):
                    cond = e if ctx == 0 else "f%d(x)" % n
                    main += "  cnt = 0; sum = 0; xr = 0; x = 0;\n  do { if (%s) { cnt++; sum += (uint16_t)x; xr ^= (uint16_t)x; } x++; } while (x != 0);\n  show(cnt); show(sum); show(xr);\n" % cond
                    ref += expected(ty, form, op, K)
                n += 1
        main += "}\n"
        src = SHOW + body + main
        for lvl in ("-O0", "-O1", "-O3"):
            out, err = run(src, lvl)
            if out != ref:
                bad += 1
                if out is None: print("FAIL %s K=%d %s: %s" % (ty, K, lvl, err))
                else:
                    ol, rl = out.split("\n"), ref.split("\n")
                    first = next((i for i in range(min(len(ol), len(rl))) if ol[i] != rl[i]), -1)
                    print("FAIL %s K=%d %s: line %d (loop %d, form %d, op %s, %s) got %s want %s" % (ty, K, lvl, first, first // 3, (first // 3) // 12, OPS[((first // 3) // 2) % 6], "function" if (first // 3) % 2 else "if", ol[first], rl[first]))
        if verbose: print("ok", ty, K)
shutil.rmtree(D, ignore_errors=True)
print("cmp16: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
