#!/usr/bin/env python3
"""Register clobber analysis (-O1 and up): a value kept in B / C / D / E survives a CALL when the callee never writes that register.
What the code looks like (no frame slot for the loop counter) and that the program still behaves like -O0, also when the callee
is recursive, has raw asm, is an extern routine with / without a clobber list, or writes the register after all.
usage: tests/clobber.py"""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
D = tempfile.mkdtemp(prefix="zazy-clob-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), D, dirs_exist_ok=True)
bad = 0
SHOW = "void show(uint16_t v) { for (uint8_t k = 0; k < 4; k++) { uint8_t n = v >> 12; putc(n < 10 ? '0' + n : 'A' + n - 10); v <<= 4; } putc('\\n'); }\n"

def build(src, lvl, *flags):
    open(D + "/c.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", lvl, *flags, "-o", D + "/c.z80", D + "/c.zz"], capture_output=True, text=True)
    if r.returncode: return None, r.stderr, ""
    subprocess.run([ASM, "c.z80", "c.bin", "c.sym"], cwd=D, check=True, capture_output=True)
    o = subprocess.run([os.path.join(ROOT, "tools", "z80run"), D + "/c.bin"], capture_output=True, text=True)
    return o.stdout, "", open(D + "/c.z80").read()

def body(asm, name):
    m = re.search(r"^@%s:\n(.*?)(?=^@(?!%s__)\w+:|^MAIN:|^;; String|\Z)" % (name, name), asm, re.M | re.S)
    return m.group(1) if m else ""

def case(name, src, fn=None, frame=None, flags=()):
    """frame: True = `fn` must keep a frame slot at -O1..-O3, False = it must not"""
    global bad
    ref, err, _ = build(src, "-O0", *flags)
    if ref is None or not ref: bad += 1; print("FAIL %s: -O0: %s" % (name, err[:200] or "no output")); return
    for lvl in ("-O1", "-O2", "-O3"):
        out, err, asm = build(src, lvl, *flags)
        if out != ref: bad += 1; print("FAIL %s %s: output %r, -O0 gave %r %s" % (name, lvl, out, ref, err[:200])); continue
        if fn is not None and frame is not None:
            has = "(IX+" in body(asm, fn)
            if has != frame: bad += 1; print("FAIL %s %s: %s should %shave a frame slot\n%s" % (name, lvl, fn, "" if frame else "not ", body(asm, fn)))

LEAF = "uint8_t out[16]; uint8_t pos;\nvoid put(uint8_t c) { out[pos] = c; pos++; }\n"
case("counter survives a leaf call", SHOW + LEAF + "void f() { for (uint8_t i = 0; i < 10; i++) put(i); }\nvoid main() { f(); for (uint8_t k = 0; k < 10; k++) show(out[k]); show(pos); }\n", "f", False)
case("callee that writes every register", SHOW +
     "uint8_t sink;\nvoid busy(uint8_t n) { uint8_t a = n; uint16_t b = n * 7; sink = (a << (n & 3)) + (b >> 3) + n * a; }\n"
     "void f() { for (uint8_t i = 0; i < 6; i++) { busy(i); sink += i; } }\nvoid main() { f(); show(sink); }\n")
case("recursion", SHOW + "uint16_t t;\nuint8_t rec(uint8_t n) { uint8_t i; uint8_t r = 0; if (n == 0) return 1; for (i = 0; i < n; i++) r += rec(n - 1); t += r; return r; }\n"
     "void main() { show(rec(4)); show(t); }\n")
case("mutual recursion", SHOW + "uint8_t b(uint8_t n);\nuint8_t a(uint8_t n) { uint8_t k = n; if (n == 0) return 0; k += b(n - 1); return k + n; }\n"
     "uint8_t b(uint8_t n) { uint8_t k = n * 2; if (n == 0) return 0; k += a(n - 1); return k ^ n; }\nvoid main() { show(a(6)); show(b(5)); }\n")
case("raw asm in the callee", SHOW + "uint16_t s;\nvoid trash() { asm { LD C, 0x55\n LD B, 0x66\n LD D, 0x77\n LD E, 0x11 } }\n"
     "void f() { for (uint8_t i = 0; i < 5; i++) { trash(); s += i; } }\nvoid main() { f(); show(s); }\n", "f", True)
EXT = "extern uint8_t twice(uint8_t v) asm(\"@TWICE\", in(A), out(A)%s);\nasm {\n@TWICE:\n  ADD A, A\n  RET\n}\n"
case("extern with a clobber list", SHOW + EXT % ", clobber(AF)" + "uint16_t s;\nvoid f() { for (uint8_t i = 0; i < 9; i++) s += twice(i); }\nvoid main() { f(); show(s); }\n", "f", False)
case("extern without one", SHOW + EXT % "" + "uint16_t s;\nvoid f() { for (uint8_t i = 0; i < 9; i++) s += twice(i); }\nvoid main() { f(); show(s); }\n", "f", True)
case("callee calls a callee (nothing waits in a register)", SHOW + LEAF + "void put2(uint8_t c) { put(c); pos++; }\nvoid f() { for (uint8_t i = 0; i < 6; i++) put2(i); }\n"
     "void main() { f(); for (uint8_t k = 0; k < 12; k++) show(out[k]); }\n", "f", False)
case("callee calls a callee and keeps a value across it (so it destroys C)", SHOW + LEAF + "void put2(uint8_t c) { put(c); put(c ^ 1); }\nvoid f() { for (uint8_t i = 0; i < 6; i++) put2(i); }\n"
     "void main() { f(); for (uint8_t k = 0; k < 12; k++) show(out[k]); }\n", "f", True)
case("16 bit counter and a pointer across calls", SHOW + LEAF + "uint16_t acc;\nvoid f(uint8_t* p) { for (uint16_t i = 0; i < 20; i++) { put(p[i & 3]); acc += i; } }\n"
     "uint8_t src[4];\nvoid main() { src[0] = 1; src[1] = 2; src[2] = 3; src[3] = 4; f(src); show(acc); show(pos); }\n")
case("call in a condition and a value waiting", SHOW + LEAF + "uint8_t chk(uint8_t c) { return c & 1; }\nuint8_t f() { uint8_t n = 0; for (uint8_t i = 0; i < 9; i++) if (chk(i)) { put(i); n += i; } return n; }\n"
     "void main() { show(f()); show(pos); }\n")

# the map says what a function destroys
r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "-O3", "--map", "-", "-o", D + "/m.z80", D + "/c.zz"], capture_output=True, text=True)
if not re.search(r"\[destroys: [A-L ]+\]", r.stdout): bad += 1; print("FAIL --map: no [destroys: ...]")
r0 = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "-O0", "--map", "-", "-o", D + "/m.z80", D + "/c.zz"], capture_output=True, text=True)
if "destroys" in r0.stdout: bad += 1; print("FAIL --map -O0: destroys is for -O1 and up")
shutil.rmtree(D, ignore_errors=True)
print("clobber: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
