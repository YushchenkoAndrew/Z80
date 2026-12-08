#!/usr/bin/env python3
"""-O3 copies of a function for constant arguments (`emit(1, x)` calls `emit_c1`), the cost model, and the cases that must keep the generic function.
Every program must also behave like -O0.   usage: tests/clone.py"""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
D = tempfile.mkdtemp(prefix="zazy-cl-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), D, dirs_exist_ok=True)
bad = 0
SHOW = "void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }\n"

def build(src, lvl):
    open(D + "/r.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", lvl, "-o", D + "/r.z80", D + "/r.zz"], capture_output=True, text=True)
    if r.returncode: return None, r.stderr, ""
    subprocess.run([ASM, "r.z80", "r.bin", "r.sym"], cwd=D, check=True, capture_output=True)
    o = subprocess.run([os.path.join(ROOT, "tools", "z80run"), D + "/r.bin"], capture_output=True, text=True)
    return o.stdout, "", open(D + "/r.z80").read()

def case(name, src, has=(), hasnt=(), levels=("-O1", "-O2", "-O3")):
    global bad
    ref, err, _ = build(src, "-O0")
    if not ref: bad += 1; print("FAIL %s: -O0: %s" % (name, err[:200] or "no output")); return
    for lvl in levels:
        out, err, asm = build(src, lvl)
        if out != ref: bad += 1; print("FAIL %s %s: output %r, -O0 gave %r %s" % (name, lvl, out, ref, err[:200])); continue
        if lvl != "-O3": continue
        for h in has:
            if not re.search(h, asm, re.M): bad += 1; print("FAIL %s: expected /%s/\n%s" % (name, h, asm))
        for h in hasnt:
            if re.search(h, asm, re.M): bad += 1; print("FAIL %s: did not expect /%s/\n%s" % (name, h, asm))

G = "uint8_t out, acc;\n"
case("modes in a loop", SHOW + G + "void emit(uint8_t mode, uint8_t v) { if (mode == 1) out = v << 1; else if (mode == 2) out = v >> 1; else out = v + 3; acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 100; i++) { emit(1, i); emit(2, i); emit(3, i); } show(acc); }\n", has=(r"^@emit_c1:", r"^@emit_c2:", r"^@emit_c3:"), hasnt=(r"^@emit:",))
case("generic kept for a variable argument", SHOW + G + "void emit(uint8_t mode, uint8_t v) { if (mode == 1) out = v << 1; else if (mode == 2) out = v >> 1; else out = v + 3; acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 100; i++) { emit(1, i); emit(i & 3, i); } show(acc); }\n", has=(r"^@emit:", r"^@emit_c1:"))
case("address taken keeps it", SHOW + G + "void emit(uint8_t mode, uint8_t v) { if (mode == 1) out = v << 1; else out = v + 3; acc += out; }\n"
     "void (*fp)(uint8_t, uint8_t);\nvoid main() { fp = emit; for (uint8_t i = 0; i < 100; i++) { emit(1, i); fp(2, i); } show(acc); }\n", has=(r"^@emit:",))
case("recursive: no copy", SHOW + "uint16_t f(uint8_t n, uint16_t a) { if (n == 0) return a; return f(n - 1, a + n); }\nvoid main() { uint16_t s = 0; for (uint8_t i = 0; i < 20; i++) s += f(5, i); show(s); }\n", hasnt=(r"^@f_c\d",))
case("one call outside a loop: no copy", SHOW + G + "void emit(uint8_t mode, uint8_t v) { if (mode == 1) out = v << 1; else out = v + 3; acc += out; }\nvoid main() { emit(1, 5); show(acc); }\n", hasnt=(r"^@emit_c",))
case("16 bit constant", SHOW + "uint16_t t;\nvoid sc(uint16_t k, uint16_t x) { if (k == 300) t += x; else t += x + k; }\nvoid main() { for (uint16_t i = 0; i < 40; i++) { sc(300, i); sc(7, i); } show(t); }\n", has=(r"^@sc_c1:",))
case("constant second argument", SHOW + G + "void emit(uint8_t v, uint8_t mode) { if (mode == 1) out = v << 1; else if (mode == 2) out = v >> 1; else out = v + 3; acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 100; i++) { emit(i, 1); emit(i, 2); } show(acc); }\n", has=(r"^@emit_c1:",))
case("both constant", SHOW + G + "void emit(uint8_t a, uint8_t b) { if (a == b) out = 9; else out = a + b; acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 100; i++) { emit(3, 3); emit(3, 4); acc ^= i; } show(acc); }\n")
case("a loop in the function with a constant count", SHOW + G + "uint8_t buf[16];\nvoid fill(uint8_t n, uint8_t v) { for (uint8_t i = 0; i < n; i++) buf[i] = v ^ i; }\n"
     "void main() { for (uint8_t k = 0; k < 20; k++) { fill(12, k); acc += buf[11] + buf[3]; } show(acc); }\n")
case("switch inside", SHOW + G + "void sw(uint8_t m, uint8_t v) { switch (m) { case 0: out = v; break; case 1: out = v + 1; break; case 2: out = v * 3; break; case 3: out = v ^ 0x55; break; case 4: out = ~v; break; default: out = 0; } acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 60; i++) { sw(0, i); sw(2, i); sw(4, i); sw(9, i); sw(i & 7, i); } show(acc); }\n")
case("many constants: at most a few copies", SHOW + G + "void emit(uint8_t mode, uint8_t v) { if (mode == 1) out = v << 1; else if (mode == 2) out = v >> 1; else if (mode == 3) out = v + 3; else if (mode == 4) out = v ^ 7; else if (mode == 5) out = v - 1; else out = v; acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 100; i++) { emit(1, i); emit(2, i); emit(3, i); emit(4, i); emit(5, i); emit(6, i); } show(acc); }\n", hasnt=(r"^@emit_c5:",))
case("returns a value", SHOW + "uint16_t sel(uint8_t m, uint16_t x) { if (m == 0) return x + 1; if (m == 1) return x << 2; return x ^ 0x1234; }\n"
     "void main() { uint16_t s = 0; for (uint16_t i = 0; i < 50; i++) s += sel(0, i) + sel(1, i) + sel(2, i); show(s); }\n", has=(r"^@sel_c1:",))
case("the caller keeps values across the call", SHOW + G + "void emit(uint8_t mode, uint8_t v) { if (mode == 1) out = v << 1; else out = v + 3; acc += out; }\n"
     "void main() { uint8_t a = 7, b = 9; uint16_t w = 1000; for (uint8_t i = 0; i < 30; i++) { emit(1, i); emit(2, a); a += b; b ^= i; w += a + b; } show(w); show(acc); }\n")
case("a parameter changed in the body", SHOW + G + "void f(uint8_t n, uint8_t v) { while (n) { v += 3; n--; } out = v; acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 40; i++) { f(5, i); f(0, i); f(1, i); } show(acc); }\n")
case("parameter address taken", SHOW + G + "void g(uint8_t* p) { *p += 1; }\nvoid f(uint8_t n, uint8_t v) { g(&n); out = v + n; acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 40; i++) { f(5, i); f(6, i); } show(acc); }\n")
case("a call inside the function", SHOW + G + "void put1(uint8_t c) { acc += c; }\nvoid f(uint8_t n, uint8_t v) { if (n == 2) put1(v); else put1(v + n); }\n"
     "void main() { for (uint8_t i = 0; i < 40; i++) { f(2, i); f(5, i); } show(acc); }\n")
case("interrupt-free static helper", SHOW + G + "static void h(uint8_t m, uint8_t v) { if (m) out = v; else out = 0; acc += out; }\n"
     "void main() { for (uint8_t i = 0; i < 40; i++) { h(0, i); h(1, i); } show(acc); }\n")
shutil.rmtree(D, ignore_errors=True)
print("clone: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
