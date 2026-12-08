#!/usr/bin/env python3
"""-O3 expands a small leaf function at its calls; the cases where it must not, and that the result is always the -O0 one.   usage: tests/autoinline.py"""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
D = tempfile.mkdtemp(prefix="zazy-ai-")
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


case("expanded, constants fold", SHOW + "uint8_t sq(uint8_t x) { return x * x; }\nuint8_t add3(uint8_t a, uint8_t b) { return a + b + 3; }\nvoid main() { show(sq(7) + add3(1, 2) * 256); }\n", "main", hasnt=(r"CALL @(sq|add3)",))
case("expanded with a variable", SHOW + "uint8_t g;\nuint8_t add3(uint8_t a, uint8_t b) { return a + b + 3; }\nvoid main() { g = 9; g = add3(g, 5); show(g); }\n", "main", hasnt=(r"CALL @add3",))
case("16 bit", SHOW + "uint16_t scale(uint16_t v) { return (v << 2) + v; }\nuint16_t g;\nvoid main() { g = 1234; show(scale(g)); show(scale(7)); }\n", "main", hasnt=(r"CALL @scale",))
case("argument used twice, with a side effect", SHOW + "uint8_t k;\nuint8_t nx() { return ++k; }\nuint8_t dbl(uint8_t x) { return x + x; }\nvoid main() { show(dbl(nx()) * 256 + k); }\n")
case("argument with a side effect, used once", SHOW + "uint8_t k;\nuint8_t nx() { return ++k; }\nuint8_t inc(uint8_t x) { return x + 1; }\nvoid main() { show(inc(nx()) * 256 + k); }\n")
case("evaluation order of two arguments", SHOW + "uint8_t k;\nuint8_t nx() { return ++k; }\nuint8_t sub(uint8_t a, uint8_t b) { return a - b; }\nvoid main() { show(sub(nx(), nx()) * 256 + sub(nx() * 10, nx())); }\n")
case("a parameter that is assigned is no candidate", SHOW + "uint8_t f(uint8_t x) { x = x + 1; return x; }\nuint8_t g;\nvoid main() { g = 4; show(f(g) * 256 + g); }\n", "main", has=(r"CALL @f",))
case("an address taken", SHOW + "uint8_t f(uint8_t* p) { return *p + 1; }\nuint8_t g;\nvoid main() { g = 4; show(f(&g) * 256 + g); }\n")
case("a function pointer to it", SHOW + "uint8_t f(uint8_t x) { return x * 3; }\nvoid main() { uint8_t (*p)(uint8_t) = f; show(p(5) * 256 + f(6)); }\n")
case("recursion is no candidate", SHOW + "uint8_t f(uint8_t x) { return x ? f(x - 1) + 2 : 0; }\nvoid main() { show(f(9)); }\n", "main", has=(r"CALL @f",))
case("a call inside is no leaf", SHOW + "uint8_t a(uint8_t x) { return x + 1; }\nuint8_t b(uint8_t x) { return a(x) + 1; }\nvoid main() { show(b(3)); }\n", "main", has=(r"CALL @b",))
case("a big expression stays a call", SHOW + "uint8_t big(uint8_t a, uint8_t b, uint8_t c) { return (a * b + c * a - b * c) ^ (a + b + c) ^ (a - c) ^ (b << 1); }\nvoid main() { show(big(3, 5, 9)); }\n", "main", has=(r"CALL @big",))
case("a global read by the callee changes between calls", SHOW + "uint8_t g;\nuint8_t rd(uint8_t x) { return g + x; }\nvoid main() { g = 1; uint8_t a = rd(1); g = 10; uint8_t b = rd(1); show(a * 256 + b); }\n")
case("volatile read in the callee", "volatile uint8_t port;\nuint8_t rd(uint8_t x) { return port + x; }\nvoid main() { uint8_t a = rd(1); putc('0' + (a & 7)); putc('\\n'); }\n")
case("explicit inline widens like the function", SHOW + "inline uint16_t wide(uint8_t x) { return x << 4; }\nvoid main() { show(wide(255)); }\n")
case("signed arguments and results", SHOW + "int8_t neg(int8_t x) { return -x; }\nint16_t mix(int8_t a, uint8_t b) { return a * 3 + b; }\nvoid main() { show(neg(-100) * 256 + mix(-5, 200)); }\n")
case("narrowing at the argument and the result", SHOW + "uint8_t lo(uint16_t v) { return v; }\nuint16_t wide(uint8_t x) { return x << 4; }\nvoid main() { show(lo(0x1234) * 256 + (wide(255) & 255)); show(wide(0xFFF)); }\n")
case("pragma optimize 2 caller keeps the call", SHOW + "uint8_t sq(uint8_t x) { return x * x; }\n#pragma optimize 2\nvoid main() { show(sq(7)); }\n", "main", has=(r"CALL @sq",))
case("called before it is defined", SHOW + "uint8_t sq(uint8_t x);\nvoid main() { show(sq(7)); }\nuint8_t sq(uint8_t x) { return x * x; }\n")
case("a void leaf is left alone", SHOW + "uint8_t g;\nvoid setg(uint8_t v) { g = v; }\nvoid main() { setg(5); show(g); }\n")
shutil.rmtree(D, ignore_errors=True)
print("autoinline: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
