#!/usr/bin/env python3
"""switch: a jump table for a dense byte switch, the chain otherwise; every program must behave like -O0 at every level.   usage: tests/switch.py"""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
D = tempfile.mkdtemp(prefix="zazy-sw-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), D, dirs_exist_ok=True)
bad = 0
SHOW = "void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }\n"
SUM = "uint16_t sum8(uint8_t* p, uint8_t n) { uint16_t s = 0; for (uint8_t i = 0; i < n; i++) s = s * 3 + p[i]; return s; }\n"

def build(src, lvl):
    open(D + "/r.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", lvl, "-o", D + "/r.z80", D + "/r.zz"], capture_output=True, text=True)
    if r.returncode: return None, r.stderr, ""
    subprocess.run([ASM, "r.z80", "r.bin", "r.sym"], cwd=D, check=True, capture_output=True)
    o = subprocess.run([os.path.join(ROOT, "tools", "z80run"), D + "/r.bin"], capture_output=True, text=True)
    return o.stdout, "", open(D + "/r.z80").read()

def body(asm, name):
    if name == "main":
        m = re.search(r"^MAIN:\n(.*?)(?=^@ZZ_INIT|^;; String|\Z)", asm, re.M | re.S)
        return m.group(1) if m else ""
    m = re.search(r"^@%s:\n(.*?)(?=^@(?!%s__)\w+:|^MAIN:|^;; String|\Z)" % (name, name), asm, re.M | re.S)
    return m.group(1) if m else ""

def case(name, src, fn=None, has=(), hasnt=(), levels=("-O1", "-O2", "-O3"), only=("-O3",)):
    """has / hasnt are checked at the levels in `only` (the loop passes are for -O2 and up); the output at every level in `levels`"""
    global bad
    ref, err, _ = build(src, "-O0")
    if not ref: bad += 1; print("FAIL %s: -O0: %s" % (name, err[:200] or "no output")); return
    for lvl in levels:
        out, err, asm = build(src, lvl)
        if out != ref: bad += 1; print("FAIL %s %s: output %r, -O0 gave %r %s" % (name, lvl, out, ref, err[:200])); continue
        if lvl not in only: continue
        b = body(asm, fn) if fn else asm
        for h in has:
            if not re.search(h, b, re.M): bad += 1; print("FAIL %s %s: expected /%s/\n%s" % (name, lvl, h, b))
        for h in hasnt:
            if re.search(h, b, re.M): bad += 1; print("FAIL %s %s: did not expect /%s/\n%s" % (name, lvl, h, b))


def dense(n, extra=""):                       # a function with n consecutive cases, every one different
    return "".join("case %d: r = r * 3 + %d; break; " % (i, i + 1) for i in range(n)) + extra
DRIVE = "void main() { uint16_t s = 0; for (uint16_t i = 0; i < 40; i++) s = s * 7 + f(i); show(s); }\n"

case("dense 0..11 with a default", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { " + dense(12, "default: r = 99; break; ") + "} return r; }\n" + DRIVE, "f", has=(r"JP \(HL\)", r"DW "))
case("dense, no default", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { " + dense(12) + "} return r; }\n" + DRIVE, "f", has=(r"JP \(HL\)",))
case("starts at 10", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { " + "".join("case %d: r += %d; break; " % (i + 10, i * 5) for i in range(12)) + "default: r = 7; } return r; }\n" + DRIVE, "f", has=(r"SUB (10|0x0A)", r"JP \(HL\)"))
case("holes", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { case 1: r = 5; break; case 2: r = 6; break; case 4: r = 7; break; case 5: r = 8; break; case 7: r = 9; break; case 8: r = 10; break; case 9: r = 11; break; case 11: r = 12; break; case 12: r = 13; break; case 14: r = 14; break; default: r = 77; } return r; }\n" + DRIVE, "f", has=(r"JP \(HL\)",))
case("fall through", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 0; switch (x) { case 0: r += 1; case 1: r += 2; case 2: r += 4; case 3: r += 8; break; case 4: r += 16; case 5: r += 32; case 6: r += 64; break; case 7: case 8: case 9: r += 3; break; default: r = 200; } return r; }\n" + DRIVE, "f", has=(r"JP \(HL\)",))
case("default in the middle", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { case 0: r = 2; break; case 1: r = 3; break; case 2: r = 4; break; default: r = 50; break; case 3: r = 5; break; case 4: r = 6; break; case 5: r = 7; break; case 6: r = 8; break; case 7: r = 9; break; case 8: r = 10; break; } return r; }\n" + DRIVE, "f", has=(r"JP \(HL\)",))
case("signed with negative cases", SHOW + "int8_t f(int8_t x) { int8_t r = 1; switch (x) { case -4: r = 40; break; case -3: r = 30; break; case -2: r = 20; break; case -1: r = 10; break; case 0: r = 0; break; case 1: r = -10; break; case 2: r = -20; break; case 3: r = -30; break; case 4: r = -40; break; default: r = 100; } return r; }\n"
     "void main() { int16_t s = 0; for (int16_t i = -20; i < 20; i++) s = s * 3 + f(i); show(s); }\n", "f", has=(r"JP \(HL\)",))
case("whole byte range", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { case 250: r = 1; break; case 251: r = 2; break; case 252: r = 3; break; case 253: r = 4; break; case 254: r = 5; break; case 255: r = 6; break; case 0: r = 7; break; default: r = 9; } return r; }\n"
     "void main() { uint16_t s = 0; uint8_t i = 0; do { s = s * 3 + f(i); i++; } while (i != 0); show(s); }\n")
case("a stored local read only in the cases", SHOW + "uint8_t f(uint8_t x, uint8_t y) { uint8_t t = y * 3; switch (x) { case 0: return t; case 1: return t + 1; case 2: return t + 2; case 3: return t + 3; case 4: return t + 4; case 5: return t + 5; case 6: return t + 6; case 7: return t + 7; case 8: return t + 8; case 9: return t + 9; } return 0; }\n"
     "void main() { uint16_t s = 0; for (uint8_t i = 0; i < 12; i++) s = s * 3 + f(i, i + 5); show(s); }\n", "f", has=(r"JP \(HL\)",))
case("switch in a loop", SHOW + "uint8_t a[16];\nvoid main() { uint8_t acc = 0; for (uint8_t i = 0; i < 16; i++) { switch (i & 15) { " + "".join("case %d: acc += %d; break; " % (i, i * 3 + 1) for i in range(16)) + "} a[i] = acc; } uint16_t s = 0; for (uint8_t i = 0; i < 16; i++) s = s * 3 + a[i]; show(s); }\n", "main", has=(r"JP \(HL\)",))
case("two switches in one function", SHOW + "uint8_t f(uint8_t x, uint8_t y) { uint8_t r = 0; switch (x) { " + dense(10) + "} switch (y) { " + dense(10) + "} return r; }\nvoid main() { uint16_t s = 0; for (uint8_t i = 0; i < 12; i++) s = s * 7 + f(i, 11 - i); show(s); }\n", "f")
case("switch with a return value from a call", SHOW + "uint8_t g(uint8_t v) { return v + 1; }\nuint8_t f(uint8_t x) { switch (g(x)) { case 1: return 5; case 2: return 6; case 3: return 7; case 4: return 8; case 5: return 9; case 6: return 10; case 7: return 11; case 8: return 12; case 9: return 13; case 10: return 14; } return 0; }\n" + DRIVE, "f", has=(r"JP \(HL\)",))
case("a register variable survives the dispatch", SHOW + "uint8_t f(uint8_t x) { uint8_t a = x * 2, b = x + 3, r = 0; switch (x) { case 0: r = a; break; case 1: r = b; break; case 2: r = a + b; break; case 3: r = 4; break; case 4: r = 5; break; case 5: r = 6; break; case 6: r = 7; break; case 7: r = 8; break; case 8: r = 9; break; case 9: r = 10; break; } return r + a + b; }\n" + DRIVE, "f", has=(r"JP \(HL\)",))
case("few cases stay a chain", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { case 0: r = 2; break; case 1: r = 3; break; case 2: r = 4; break; } return r; }\n" + DRIVE, "f", hasnt=(r"JP \(HL\)",))
case("sparse stays a chain", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { case 0: r = 2; break; case 20: r = 3; break; case 40: r = 4; break; case 60: r = 5; break; case 80: r = 6; break; case 100: r = 7; break; case 120: r = 8; break; case 140: r = 9; break; case 160: r = 10; break; case 180: r = 11; break; } return r; }\n" + DRIVE, "f", hasnt=(r"JP \(HL\)",))
DRIVE16 = "void main() { uint16_t s = 0; uint16_t xs[12] = {0, 1, 5, 11, 12, 255, 256, 257, 1000, 1005, 0xFFF0, 0xFFFF}; for (uint8_t i = 0; i < 12; i++) for (uint8_t j = 0; j < 3; j++) s = s * 7 + f(xs[i] + j - 1); show(s); }\n"
case("16 bit, 0..11", SHOW + "uint8_t f(uint16_t x) { uint8_t r = 1; switch (x) { " + dense(12) + "default: r = 90; } return r; }\n" + DRIVE16, "f", has=(r"JP \(HL\)",))
case("16 bit, a high base", SHOW + "uint8_t f(uint16_t x) { uint8_t r = 1; switch (x) { " + "".join("case %d: r += %d; break; " % (i + 1000, i * 5) for i in range(10)) + "default: r = 7; } return r; }\n" + DRIVE16, "f", has=(r"JP \(HL\)", r"SBC A"))
case("16 bit, a base that crosses a 256 boundary", SHOW + "uint8_t f(uint16_t x) { uint8_t r = 1; switch (x) { " + "".join("case %d: r += %d; break; " % (i + 250, i * 5) for i in range(12)) + "default: r = 7; } return r; }\n" + DRIVE16, "f", has=(r"JP \(HL\)",))
case("16 bit signed, negative and positive", SHOW + "uint8_t f(int16_t x) { uint8_t r = 1; switch (x) { " + "".join("case %d: r += %d; break; " % (i - 5, i * 5) for i in range(11)) + "default: r = 7; } return r; }\n"
     "void main() { uint16_t s = 0; for (int16_t i = -300; i < 300; i += 7) s = s * 7 + f(i); for (int16_t i = -8; i < 8; i++) s = s * 3 + f(i); show(s); }\n", "f", has=(r"JP \(HL\)",))
case("16 bit, 0xFFF0 and up", SHOW + "uint8_t f(uint16_t x) { uint8_t r = 1; switch (x) { " + "".join("case %d: r += %d; break; " % (0xFFF0 + i, i * 5) for i in range(16)) + "default: r = 7; } return r; }\n" + DRIVE16, "f", has=(r"JP \(HL\)",))
case("enum", SHOW + "enum Op { A0, A1, A2, A3, A4, A5, A6, A7, A8, A9, A10 };\nuint8_t f(enum Op o) { switch (o) { case A0: return 1; case A1: return 2; case A2: return 3; case A3: return 4; case A4: return 5; case A5: return 6; case A6: return 7; case A7: return 8; case A8: return 9; case A9: return 10; case A10: return 11; } return 0; }\n"
     "void main() { uint16_t s = 0; for (uint8_t i = 0; i < 14; i++) s = s * 3 + f(i); show(s); }\n", "f", has=(r"JP \(HL\)",))
case("16 bit sparse stays a chain", SHOW + "uint8_t f(uint16_t x) { uint8_t r = 1; switch (x) { " + "".join("case %d: r += %d; break; " % (i * 300, i) for i in range(10)) + "default: r = 7; } return r; }\n" + DRIVE16, "f", hasnt=(r"JP \(HL\)",))
# ---- binary search
def sparse(vals): return "".join("case %d: r = r * 3 + %d; break; " % (v, i + 1) for i, v in enumerate(vals))
SPARSE = [0, 7, 19, 33, 47, 60, 81, 99, 120, 133, 150, 171, 200, 222, 250]
SDRIVE = "void main() { uint16_t s = 0; for (uint16_t i = 0; i < 256; i++) s = s * 7 + f(i); show(s); }\n"
case("search, unsigned", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { " + sparse(SPARSE) + "default: r = 3; } return r; }\n" + SDRIVE, "f", has=(r"JR C|JP C",), hasnt=(r"JP \(HL\)",))
case("search, no default", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { " + sparse(SPARSE) + "} return r; }\n" + SDRIVE, "f", has=(r"JR C|JP C",))
case("search, signed", SHOW + "int8_t f(int8_t x) { int8_t r = 1; switch (x) { " + sparse([-128, -100, -77, -50, -20, -1, 0, 3, 40, 77, 100, 127]) + "default: r = 3; } return r; }\n"
     "void main() { uint16_t s = 0; for (int16_t i = -128; i < 128; i++) s = s * 7 + f(i); show(s); }\n", "f", has=(r"ADD A, 0x80",))
case("search, fall through and default in the middle", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { case 3: r += 1; case 9: r += 2; break; case 20: r += 4; default: r += 8; break; " + "".join("case %d: r += %d; break; " % (v, v) for v in (30, 50, 70, 90, 110, 130, 150, 170, 190, 210)) + "} return r; }\n" + SDRIVE, "f", has=(r"JR C|JP C",))
case("search, the extremes 0 and 255", SHOW + "uint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { " + sparse([0, 1, 30, 60, 90, 120, 150, 180, 210, 254, 255]) + "default: r = 3; } return r; }\n" + SDRIVE, "f")
case("search, 8 and 9 and 12 cases (every split)", SHOW + "".join("uint8_t f%d(uint8_t x) { uint8_t r = 1; switch (x) { %sdefault: r = 3; } return r; }\n" % (n, sparse([v * 11 + 2 for v in range(n)])) for n in range(8, 20))
     + "void main() { uint16_t s = 0; for (uint16_t i = 0; i < 256; i++) s = s * 7 + f8(i) + f9(i) * 3 + f10(i) + f11(i) + f12(i) + f13(i) + f14(i) + f15(i) + f16(i) + f17(i) + f18(i) + f19(i); show(s); }\n")
case("pragma optimize 0 keeps the chain", SHOW + "#pragma optimize 0\nuint8_t f(uint8_t x) { uint8_t r = 1; switch (x) { " + dense(12) + "} return r; }\n#pragma optimize 3\n" + DRIVE, "f", hasnt=(r"JP \(HL\)",))
shutil.rmtree(D, ignore_errors=True)
print("switch: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
