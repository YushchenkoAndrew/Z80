#!/usr/bin/env python3
"""Loops at -O2 / -O3: array walks with a pointer (`A[i]` -> a pointer in BC / DE), DJNZ for counters nothing else reads, and the cases that must be left alone.
Every program must also behave like -O0.   usage: tests/loops.py"""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
D = tempfile.mkdtemp(prefix="zazy-lp-")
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

# ---- pointer walks
case("fill", SHOW + "uint8_t buf[64];\nvoid fill(uint8_t v) { for (uint8_t i = 0; i < 12; i++) buf[i] = v; }\nvoid main() { fill(7); uint16_t s = 0; for (uint8_t i = 0; i < 64; i++) s += buf[i] * (i + 1); show(s); }\n",
     "fill", has=(r"DJNZ", r"INC (DE|BC)"), hasnt=(r"ADD HL, (DE|BC)", r"CP 0x40"))
case("start not at 0 and <=", SHOW + "uint8_t a[32];\nvoid f() { for (uint8_t i = 3; i <= 20; i++) a[i] = i * 5; }\nvoid main() { f(); uint16_t s = 0; for (uint8_t i = 0; i < 32; i++) s = s * 3 + a[i]; show(s); }\n", "f", has=(r"INC (DE|BC)",))
case("16 bit elements", SHOW + "uint16_t w[20];\nvoid f() { for (uint8_t i = 0; i < 20; i++) w[i] = i * 300; }\nvoid main() { f(); uint16_t s = 0; for (uint8_t i = 0; i < 20; i++) s ^= w[i] + i; show(s); }\n"
     , "f")
case("struct array", SHOW + "struct P { uint8_t x; uint8_t y; uint16_t w; };\nstruct P pts[8];\nvoid mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += 1 + i; pts[i].y += pts[i].x; pts[i].w = pts[i].y * 3; } }\n"
     "void main() { for (uint8_t k = 0; k < 3; k++) mv(); uint16_t s = 0; for (uint8_t i = 0; i < 8; i++) s += pts[i].x + pts[i].y + pts[i].w; show(s); }\n", "mv")
case("copy through two pointers", SHOW + "uint8_t a[16]; uint8_t b[16];\nvoid cp(uint8_t* d, uint8_t* s) { for (uint8_t i = 0; i < 16; i++) d[i] = s[i]; }\n"
     "void main() { for (uint8_t i = 0; i < 16; i++) b[i] = i * 11; cp(a, b); uint16_t s = 0; for (uint8_t i = 0; i < 16; i++) s = s * 5 + a[i]; show(s); }\n", "cp")
case("pointer parameter walked", SHOW + "uint8_t d[40];\nvoid zero(uint8_t* p, uint8_t v) { for (uint8_t i = 0; i < 40; i++) p[i] = v ^ i; }\nvoid main() { zero(d, 0x5A); uint16_t s = 0; for (uint8_t i = 0; i < 40; i++) s = s * 3 + d[i]; show(s); }\n", "zero", has=(r"INC (DE|BC)",), hasnt=(r"ADD HL, (DE|BC)",))
case("pointer parameter", SHOW + SUM + "uint8_t d[10];\nvoid main() { for (uint8_t i = 0; i < 10; i++) d[i] = 200 - i * 13; show(sum8(d, 10)); }\n", "sum8")
case("local array", SHOW + "uint16_t f() { uint8_t t[12]; for (uint8_t i = 0; i < 12; i++) t[i] = i * 9; uint16_t s = 0; for (uint8_t i = 0; i < 12; i++) s = s * 7 + t[i]; return s; }\nvoid main() { show(f()); }\n", "f")
case("two dimensions", SHOW + "uint8_t m[4][5];\nvoid main() { for (uint8_t r = 0; r < 4; r++) for (uint8_t c = 0; c < 5; c++) m[r][c] = r * 10 + c; uint16_t s = 0; for (uint8_t r = 0; r < 4; r++) for (uint8_t c = 0; c < 5; c++) s = s * 3 + m[r][c]; show(s); }\n")
case("16 bit counter", SHOW + "uint8_t big[600];\nvoid main() { for (uint16_t i = 0; i < 600; i++) big[i] = i; uint16_t s = 0; for (uint16_t i = 0; i < 600; i++) s += big[i]; show(s); }\n")
case("signed counter", SHOW + "int8_t a[100];\nvoid main() { for (int8_t i = 0; i < 100; i++) a[i] = i - 50; int16_t s = 0; for (int8_t i = 0; i < 100; i++) s += a[i]; show(s); }\n")
case("break and continue", SHOW + "uint8_t a[20];\nvoid main() { for (uint8_t i = 0; i < 20; i++) a[i] = i * 13; uint16_t s = 0; for (uint8_t i = 0; i < 20; i++) { if (a[i] == 39) continue; if (a[i] > 200) break; s = s * 3 + a[i]; } show(s); }\n")
case("the last index", SHOW + "uint8_t a[255];\nvoid main() { for (uint8_t i = 0; i < 255; i++) a[i] = i ^ 0x5A; uint16_t s = 0; for (uint8_t i = 0; i < 255; i++) s += a[i]; show(s); show(a[254]); }\n")
case("a loop that does not run", SHOW + "uint8_t a[8];\nvoid main() { a[0] = 9; for (uint8_t i = 5; i < 5; i++) a[i] = 1; for (uint8_t i = 6; i < 3; i++) a[i] = 1; show(a[0] + a[5]); }\n")
# ---- left alone
case("i changed in the body", SHOW + "uint8_t a[20];\nvoid main() { uint8_t j = 0; for (uint8_t i = 0; i < 20; i++) { a[i] = i; i++; j++; } show(a[0] + a[2] + a[3] + j); }\n", has=(), hasnt=(r"\$p",))
case("pointer changed in the body", SHOW + "uint8_t a[20];\nuint16_t f(uint8_t* p) { uint16_t s = 0; for (uint8_t i = 0; i < 9; i++) { s += p[i]; p++; } return s; }\n"
     "void main() { for (uint8_t i = 0; i < 20; i++) a[i] = i * 3; show(f(a)); }\n")
case("pointer reachable through its address", SHOW + "uint8_t a[20]; uint8_t* g;\nvoid bump() { g++; }\nuint16_t f() { uint8_t* p = a; uint8_t** q = &p; uint16_t s = 0; for (uint8_t i = 0; i < 9; i++) { s += p[i]; *q = *q + 1; } return s; }\n"
     "void main() { for (uint8_t i = 0; i < 20; i++) a[i] = i * 3; show(f()); }\n")
case("global pointer is not walked", SHOW + "uint8_t a[20]; uint8_t* g;\nvoid bump() { g++; }\nuint16_t f() { uint16_t s = 0; for (uint8_t i = 0; i < 9; i++) { s += g[i]; bump(); } return s; }\n"
     "void main() { for (uint8_t i = 0; i < 20; i++) a[i] = i * 3; g = a; show(f()); }\n")
case("counter does not fit the bound", SHOW + "uint8_t a[8];\nvoid main() { uint8_t n = 0; for (uint8_t i = 0; i < 256; i++) { n++; if (n == 100) break; } a[0] = n; show(a[0]); }\n")
case("goto in the loop", SHOW + "uint8_t a[8];\nvoid main() { for (uint8_t i = 0; i < 8; i++) { a[i] = i; if (i == 5) goto out; } out: show(a[5] + a[6]); }\n")
case("volatile array", "volatile uint8_t port[4];\nuint8_t sink;\nvoid main() { for (uint8_t i = 0; i < 4; i++) port[i] = i; for (uint8_t i = 0; i < 4; i++) sink += port[i]; putc('0' + sink); putc('\\n'); }\n")
# ---- DJNZ
case("while (n) with n--", SHOW + "uint8_t x;\nvoid w(uint8_t n) { while (n) { x ^= 1; n--; } }\nvoid main() { w(200); show(x); w(0); show(x); w(3); show(x); }\n", "w", has=(r"DJNZ",), hasnt=(r"DEC B$",))
case("counter read in the body", SHOW + "uint8_t o[8]; uint8_t p;\nvoid put(uint8_t c) { o[p] = c; p++; }\nvoid f() { for (uint8_t i = 0; i < 8; i++) put(i * 3); }\nvoid main() { f(); show(o[7] + o[3]); }\n", "f")
case("repeat n times", SHOW + "uint8_t x;\nvoid tick() { x += 3; }\nvoid f() { for (uint8_t i = 0; i < 10; i++) tick(); }\nvoid main() { f(); show(x); }\n", "f", has=(r"DJNZ",))
case("callee keeps B", SHOW + "uint8_t x;\nvoid tick() { x += 3; }\nvoid f(uint8_t n) { for (uint8_t i = 0; i < n; i++) tick(); }\nvoid main() { f(0); show(x); f(5); show(x); }\n", "f")
case("callee destroys the counter", SHOW + "uint8_t x;\nvoid tick(uint8_t a, uint8_t b, uint8_t c) { x += a + b + c; }\nvoid f() { for (uint8_t i = 0; i < 6; i++) tick(i, 2, 3); }\nvoid main() { f(); show(x); }\n", "f")
case("result of the loop in A", SHOW + "uint8_t f(uint8_t n) { uint8_t x = 0; while (n) { x ^= n; n--; } return n + x; }\nvoid main() { show(f(0)); show(f(9)); show(f(200)); }\n", "f")
case("loop in a loop", SHOW + "uint16_t s;\nvoid f() { for (uint8_t i = 0; i < 7; i++) for (uint8_t j = 0; j < 9; j++) s += 3; }\nvoid main() { f(); show(s); }\n", "f", has=(r"DJNZ",))
# ---- block operations
case("copy 16 bytes", SHOW + "uint8_t a[16]; uint8_t b[16];\nvoid cp(uint8_t* d, uint8_t* s) { for (uint8_t i = 0; i < 16; i++) d[i] = s[i]; }\n"
     "void main() { for (uint8_t i = 0; i < 16; i++) b[i] = i * 11; cp(a, b); uint16_t s = 0; for (uint8_t i = 0; i < 16; i++) s = s * 5 + a[i]; show(s); }\n", "cp", has=(r"LDIR",), hasnt=(r"DJNZ", r"JR"))
case("copy words", SHOW + "uint16_t a[6]; uint16_t b[6];\nvoid main() { for (uint8_t i = 0; i < 6; i++) b[i] = i * 1111; for (uint8_t i = 0; i < 6; i++) a[i] = b[i]; uint16_t s = 0; for (uint8_t i = 0; i < 6; i++) s = s * 3 + a[i]; show(s); }\n", "main", has=(r"LDIR",))
case("copy with a count that may be 0", SHOW + "uint8_t a[16]; uint8_t b[16];\nvoid cp(uint8_t n) { for (uint8_t i = 0; i < n; i++) a[i] = b[i]; }\n"
     "void main() { for (uint8_t i = 0; i < 16; i++) { a[i] = 0; b[i] = i + 1; } cp(0); show(a[0]); cp(5); show(a[0] + a[4] + a[5]); cp(16); show(a[15]); }\n", "cp", has=(r"LDIR",))
case("copy with a 16 bit count", SHOW + "uint8_t a[300]; uint8_t b[300];\nvoid cp(uint16_t n) { for (uint16_t i = 0; i < n; i++) a[i] = b[i]; }\n"
     "void main() { for (uint16_t i = 0; i < 300; i++) b[i] = i; cp(0); show(a[1]); cp(299); show(a[298] + a[299]); cp(300); show(a[299]); }\n", "cp", has=(r"LDIR",))
case("overlapping copy goes forward like the loop", SHOW + "uint8_t a[12];\nvoid main() { for (uint8_t i = 0; i < 12; i++) a[i] = i + 1; uint8_t* d = a + 1; for (uint8_t i = 0; i < 8; i++) d[i] = a[i]; uint16_t s = 0; for (uint8_t i = 0; i < 12; i++) s = s * 3 + a[i]; show(s); }\n")
case("start at 3", SHOW + "uint8_t a[16]; uint8_t b[16];\nvoid main() { for (uint8_t i = 0; i < 16; i++) b[i] = i + 1; for (uint8_t i = 3; i < 11; i++) a[i] = b[i]; uint16_t s = 0; for (uint8_t i = 0; i < 16; i++) s = s * 3 + a[i]; show(s); }\n", "main", has=(r"LDIR",))
case("different element sizes are no copy", SHOW + "uint8_t a[8]; uint16_t b[8];\nvoid main() { for (uint8_t i = 0; i < 8; i++) b[i] = i * 300; for (uint8_t i = 0; i < 8; i++) a[i] = b[i]; uint16_t s = 0; for (uint8_t i = 0; i < 8; i++) s = s * 3 + a[i]; show(s); }\n", "main", hasnt=(r"LDIR",))
case("a count that the copy itself can change is no copy", SHOW + "uint8_t a[16]; uint8_t n;\nvoid main() { for (uint8_t i = 0; i < 16; i++) a[i] = i + 1; n = 5; for (uint8_t i = 0; i < n; i++) a[i + 0] = a[i]; show(a[0] + n); }\n")
case("fill 64", SHOW + "uint8_t a[64];\nvoid fill(uint8_t v) { for (uint8_t i = 0; i < 64; i++) a[i] = v; }\nvoid main() { fill(9); uint16_t s = 0; for (uint8_t i = 0; i < 64; i++) s += a[i]; show(s); }\n", "fill", has=(r"ZZ_MEMSET",))
case("fill with an expression of variables", SHOW + "uint8_t a[40]; uint8_t k;\nvoid fill(uint8_t v) { for (uint8_t i = 0; i < 40; i++) a[i] = v + k * 2 + 1; }\nvoid main() { k = 3; fill(9); show(a[0] + a[39]); }\n", "fill", has=(r"ZZ_MEMSET",))
case("fill with the counter is no fill", SHOW + "uint8_t a[40];\nvoid main() { for (uint8_t i = 0; i < 40; i++) a[i] = i; show(a[0] + a[39]); }\n", "main", hasnt=(r"ZZ_MEMSET",))
case("fill with a changing value is no fill", SHOW + "uint8_t a[40]; uint8_t k;\nuint8_t nx() { k += 3; return k; }\nvoid main() { for (uint8_t i = 0; i < 40; i++) a[i] = nx(); show(a[0] + a[39]); }\n", "main", hasnt=(r"ZZ_MEMSET",))
case("fill with a count that may be 0", SHOW + "uint8_t a[16];\nvoid fill(uint8_t n) { for (uint8_t i = 0; i < n; i++) a[i] = 0x55; }\nvoid main() { fill(0); show(a[0]); fill(7); show(a[6] + a[7]); }\n", "fill", has=(r"ZZ_MEMSET",))
case("small fill stays a loop", SHOW + "uint8_t a[8];\nvoid main() { for (uint8_t i = 0; i < 8; i++) a[i] = 4; show(a[0] + a[7]); }\n", "main", hasnt=(r"ZZ_MEMSET",))
case("volatile destination", "volatile uint8_t a[20]; uint8_t b[20];\nvoid main() { for (uint8_t i = 0; i < 20; i++) b[i] = i; for (uint8_t i = 0; i < 20; i++) a[i] = b[i]; putc('0' + a[3] % 10); putc('\\n'); }\n", "main", hasnt=(r"LDIR",))
# ---- loop shape: entry test elided only when nothing reads what it leaves behind
case("counter known to pass the first test", SHOW + "uint8_t a[8];\nvoid main() { uint8_t x = 5; for (uint8_t i = 0; i < 8; i++) { x ^= i; x += a[i] + 1; a[i] = x; } show(x); }\n")
case("A computed before the loop is read by the body", SHOW + "uint8_t f(uint8_t a, uint8_t c) { uint8_t b = 0; a ^= c; while (b < 2) { a ^= c; a += c; c = a; b++; } return a; }\nvoid main() { show(f(3, 9)); show(f(200, 77)); }\n", "f")
case("loop with a return in the test", SHOW + "uint8_t g(uint8_t n) { uint8_t s = 0; for (uint8_t i = 0; i < 6; i++) { s += n ^ i; if (s > 200) return s; } return s + 1; }\nvoid main() { show(g(0) + g(100) + g(250)); }\n", "g")
case("zero iterations", SHOW + "uint8_t a[4];\nvoid f(uint8_t n) { uint8_t i = 0; while (i < n) { a[i & 3] += i; i++; } }\nvoid main() { f(0); f(3); show(a[0] + a[1] + a[2]); }\n", "f")
case("increment of a byte through a pointer", SHOW + "uint8_t c;\nvoid f(uint8_t* p) { (*p)++; (*p)++; }\nvoid main() { c = 250; f(&c); show(c); }\n", "f")
case("pointer stepped several times", SHOW + "uint8_t a[16];\nvoid f(uint8_t* p) { for (uint8_t i = 0; i < 4; i++) { *p = i + 1; p += 3; } }\nvoid main() { f(a); uint16_t s = 0; for (uint8_t i = 0; i < 16; i++) s = s * 3 + a[i]; show(s); }\n", "f")
case("pointer swap", SHOW + "uint8_t a[4]; uint8_t b[4];\nvoid f(uint8_t* p, uint8_t* q) { for (uint8_t i = 0; i < 4; i++) { uint8_t* t = p; p = q; q = t; *p += i + 1; } }\nvoid main() { f(a, b); show(a[0] * 256 + b[0]); }\n", "f")
# ---- 16 bit counters: n-- / n++ through the pair, a postfix value tested for zero
case("16 bit while (n--)", SHOW + "uint16_t s;\nvoid f(uint16_t n) { while (n--) { s += 3; } show(n); }\nvoid main() { f(0); f(1); f(2); f(255); f(256); f(257); show(s); }\n", "f", hasnt=(r"DEC HL",))
case("16 bit while (n) { n--; }", SHOW + "uint8_t x;\nvoid f(uint16_t n) { while (n) { x ^= 1; n--; } show(x); }\nvoid main() { f(0); f(1); f(300); f(511); }\n", "f", has=(r"DEC BC",), hasnt=(r"DEC HL",))
case("16 bit do while (n--)", SHOW + "uint16_t s;\nvoid f(uint16_t n) { do { s += 5; } while (n--); show(n); }\nvoid main() { f(0); f(3); f(256); show(s); }\n", "f")
case("16 bit prefix --n", SHOW + "uint16_t s;\nvoid f(uint16_t n) { while (--n) { s += 7; } }\nvoid main() { f(1); f(2); f(300); show(s); }\n", "f")
case("16 bit n++ tested", SHOW + "uint16_t s;\nvoid f(uint16_t n) { while (n++ != 700) { s += 1; } show(n); }\nvoid main() { f(0); f(695); f(699); show(s); }\n", "f")
case("16 bit count up to a variable", SHOW + "uint16_t s;\nvoid f(uint16_t n) { uint16_t i = 0; while (i++ < n) { s += i; } show(i); }\nvoid main() { f(0); f(1); f(300); show(s); }\n", "f")
# ---- 16 bit counted loops: `i < K` ends on an equality (low byte first), the compare by constant with == / != in two byte tests
EQ = "uint16_t s;\n"
case("16 bit i < K accumulates", SHOW + EQ + "void f() { for (uint16_t i = 0; i < 1000; i++) s += i; }\nvoid main() { f(); show(s); }\n", "f", has=(r"CP 232", r"JR NZ"), hasnt=(r"SBC HL", r"SUB 232"))
case("16 bit i < K low byte 0", SHOW + EQ + "void f() { for (uint16_t i = 0; i < 768; i++) s += i ^ 5; }\nvoid main() { f(); show(s); }\n", "f", has=(r"OR [AC]\n\s+JR NZ",), hasnt=(r"SBC HL",))
case("16 bit i < K high byte 0", SHOW + EQ + "void f() { for (uint16_t i = 250; i < 258; i++) s = s * 3 + i; }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit start == K: no round", SHOW + EQ + "void f() { for (uint16_t i = 300; i < 300; i++) s += 1; }\nvoid main() { s = 9; f(); show(s); }\n", "f")
case("16 bit start 1 round", SHOW + EQ + "void f() { for (uint16_t i = 299; i < 300; i++) s += i; }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit K = 65535", SHOW + EQ + "void f() { for (uint16_t i = 65530; i < 65535; i++) s += i; }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit i < K body writes i", SHOW + EQ + "void f() { for (uint16_t i = 0; i < 300; i++) { s += 1; if (i == 10) i = 400; } }\nvoid main() { f(); show(s); }\n", "f", hasnt=(r"CP 44\b",))
case("16 bit i < K body steps i", SHOW + EQ + "void f() { for (uint16_t i = 0; i < 301; i++) { s += 1; i++; } }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit i < K address taken", SHOW + EQ + "uint16_t* q;\nvoid f() { for (uint16_t i = 0; i < 300; i++) { q = &i; s += 1; if (i == 5) *q = 400; } }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit i < K step += 2", SHOW + EQ + "void f() { for (uint16_t i = 0; i < 301; i += 2) s += 1; }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit i < K break/continue", SHOW + EQ + "void f() { for (uint16_t i = 0; i < 600; i++) { if (i == 20) continue; if (i == 500) break; s += i; } }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit i < K with calls", SHOW + EQ + "void g(uint16_t v) { s += v; }\nvoid f() { for (uint16_t i = 0; i < 400; i++) g(i); }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit i < K signed", SHOW + EQ + "void f() { int16_t t = 0; for (int16_t i = 0; i < 32767; i++) t += 1; s = t; }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit i < K nested", SHOW + EQ + "void f() { for (uint16_t i = 0; i < 40; i++) for (uint16_t j = 250; j < 262; j++) s += i ^ j; }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit i < K shadow", SHOW + EQ + "void f() { for (uint16_t i = 0; i < 300; i++) { uint16_t k = i; { uint16_t i = 5; s += i; } s += k; } }\nvoid main() { f(); show(s); }\n", "f")
case("16 bit == K / != K compares", SHOW + EQ + "void f(uint16_t x) { if (x == 0x1234) s += 1; if (x != 0x1200) s += 2; if (x == 0x0034) s += 4; if (x != 0x1235) s += 8; if (x == 256) s += 16; if (x != 255) s += 32; }\n"
     "void main() { f(0x1234); f(0x1200); f(0x34); f(0x1235); f(0x0134); f(0x3412); f(256); f(255); f(0); show(s); }\n", "f")
# ---- neighbouring bytes combined (second one read first into a temporary), the counter that moves to B for DJNZ
PTS = "struct P { uint8_t x; uint8_t y; uint16_t w; };\nstruct P pts[8];\n"
def ptsmain(extra=""): return "void main() { for (uint8_t i = 0; i < 8; i++) { pts[i].x = i * 37 + 5; pts[i].y = 200 - i * 29; pts[i].w = i; } mv(); uint16_t s = 0; for (uint8_t i = 0; i < 8; i++) s = s * 3 + pts[i].x + pts[i].y * 5 + pts[i].w; show(s); %s}\n" % extra
case("pts x then y", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += 1; pts[i].y += pts[i].x; } }\n" + ptsmain(), "mv", has=(r"DJNZ", r"ADD A, \(HL\)"), hasnt=(r"LD B, \(HL\)", r"DEC HL"))
case("pts y += x with AND", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].y &= pts[i].x; } }\n" + ptsmain(), "mv")
case("pts y |= x", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].y |= pts[i].x; } }\n" + ptsmain(), "mv")
case("pts y ^= x", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].y ^= pts[i].x; } }\n" + ptsmain(), "mv")
case("pts x += y", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += pts[i].y; } }\n" + ptsmain(), "mv")
case("pts y -= x (not commutative)", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].y -= pts[i].x; } }\n" + ptsmain(), "mv")
case("pts x -= y (not commutative)", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x -= pts[i].y; } }\n" + ptsmain(), "mv")
case("pts sum into a local", SHOW + PTS + "uint8_t acc;\nvoid mv() { uint8_t a = 0; for (uint8_t i = 0; i < 8; i++) { a += pts[i].x + pts[i].y; } acc = a; }\n" + ptsmain("show(acc);"), "mv")
case("pts counter used in the body", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += 1; pts[i].y += i; } }\n" + ptsmain(), "mv")
case("pts counter after the loop", SHOW + PTS + "uint8_t last;\nvoid mv() { uint8_t i; for (i = 0; i < 8; i++) { pts[i].x += 1; pts[i].y += pts[i].x; } last = i; }\n" + ptsmain("show(last);"), "mv")
case("pts with a call in the loop", SHOW + PTS + "uint8_t t;\nvoid bump() { t++; }\nvoid mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += 1; bump(); pts[i].y += pts[i].x; } }\n" + ptsmain("show(t);"), "mv")
case("counter lives across a call that uses B", SHOW + PTS + "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += 1; pts[i].y += pts[i].x; } }\nvoid main() { for (uint8_t k = 0; k < 3; k++) mv(); uint16_t s = 0; for (uint8_t i = 0; i < 8; i++) s = s * 5 + pts[i].x + pts[i].y; show(s); }\n", "main", hasnt=(r"INC B\n(?:.*\n)*?.*CALL @mv",))
# ---- chains of constants
CH = "uint8_t a, b, c, d;\nuint16_t w;\n"
case("add chain", SHOW + CH + "void f(uint8_t x) { a = x + 5 + 3; b = (x + 200) + 100; c = x - 2 - 3; d = (x + 7) - 3; }\nvoid main() { f(0); show(a * 256 + b); show(c * 256 + d); f(250); show(a * 256 + b); show(c * 256 + d); }\n", "f", has=(r"ADD A, 8\b", r"ADD A, 44\b", r"SUB 5\b", r"ADD A, 4\b"), hasnt=(r"ADD A, 5\b", r"SUB 2\b"))
case("add chain to nothing", SHOW + CH + "void f(uint8_t x) { a = x + 5 - 5; b = x + 255 + 1; }\nvoid main() { f(77); show(a * 256 + b); }\n", "f", hasnt=(r"ADD A", r"SUB ", r"INC A", r"DEC A"))
case("add chain: carry is read", SHOW + CH + "uint8_t g(uint8_t x) { uint8_t y = x + 250; if (y < 250) return 1; return y + 6 < 6; }\nvoid main() { show(g(0) * 256 + g(5)); show(g(250) * 256 + g(255)); }\n")
case("inc chain", SHOW + CH + "void f() { a++; a++; a++; b--; b--; b--; b--; }\nvoid main() { a = 254; b = 2; f(); show(a * 256 + b); }\n", "f", hasnt=(r"INC A\n\s+INC A", r"DEC A\n\s+DEC A"))
case("logic chains", SHOW + CH + "void f(uint8_t x) { a = (x ^ 0x0F) ^ 0xF0; b = (x & 0x3F) & 0x0F; c = (x | 1) | 4; d = (x & 0xF0) & 0x0F; }\nvoid main() { f(0x5A); show(a * 256 + b); show(c * 256 + d); f(0xFF); show(a * 256 + b); show(c * 256 + d); }\n", "f", has=(r"XOR 255\b|XOR 0xFF\b", r"AND 15\b|AND 0x0F\b", r"OR 5\b"), hasnt=(r"XOR 0x0F\n", r"OR 1\n"))
case("logic chain flags used", SHOW + CH + "uint8_t g(uint8_t x) { if (((x & 0xF0) & 0x0F) == 0) return 7; return 3; }\nvoid main() { show(g(0x5A) * 256 + g(0)); }\n")
case("16 bit add on top of increments", SHOW + CH + "void f() { w = w + 3 + 4; w = w - 1 + 300; w = w + 1 - 1; w += 2; w += 0x1000 - 2; }\nvoid main() { w = 65530; f(); show(w); w = 5; f(); show(w); }\n", "f", hasnt=(r"INC HL\n\s+INC HL\n\s+INC HL\n\s+LD DE",))
shutil.rmtree(D, ignore_errors=True)
print("loops: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
