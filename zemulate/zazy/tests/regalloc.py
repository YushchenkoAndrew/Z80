#!/usr/bin/env python3
"""Frame slots in registers (-O1 and up): 16 bit values as real BC pairs (C = low, B = high), copy propagation, and that the allocation
does not trade a hot 8 bit counter for a 16 bit value that is read less often. Every program must also behave like -O0.
usage: tests/regalloc.py"""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
D = tempfile.mkdtemp(prefix="zazy-ra-")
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

def body(asm, name):
    m = re.search(r"^@%s:\n(.*?)(?=^@(?!%s__)\w+:|^MAIN:|^;; String|\Z)" % (name, name), asm, re.M | re.S)
    return m.group(1) if m else ""

def case(name, src, fn=None, has=(), hasnt=(), levels=("-O1", "-O2", "-O3")):
    global bad
    ref, err, _ = build(src, "-O0")
    if not ref: bad += 1; print("FAIL %s: -O0: %s" % (name, err[:200] or "no output")); return
    for lvl in levels:
        out, err, asm = build(src, lvl)
        if out != ref: bad += 1; print("FAIL %s %s: output %r, -O0 gave %r %s" % (name, lvl, out, ref, err[:200])); continue
        b = body(asm, fn) if fn else asm
        for h in has:
            if not re.search(h, b, re.M): bad += 1; print("FAIL %s %s: expected /%s/\n%s" % (name, lvl, h, b))
        for h in hasnt:
            if re.search(h, b, re.M): bad += 1; print("FAIL %s %s: did not expect /%s/\n%s" % (name, lvl, h, b))

case("16 bit counter is a BC pair", SHOW + "uint16_t big;\nvoid k() { for (uint16_t i = 0; i < 1000; i++) big += i; }\nvoid main() { k(); show(big); }\n", "k",
     has=(r"ADD HL, BC", r"INC BC"), hasnt=(r"\(IX\+", r"LD E, [BC]", r"LD B, L"))
case("16 bit down counter", SHOW + "uint16_t n;\nvoid k() { for (uint16_t i = 700; i > 0; i--) n += 3; }\nvoid main() { k(); show(n); }\n", "k", has=(r"DEC (BC|DE)", r"OR [CE]"), hasnt=(r"\(IX\+", r"SBC A"))
case("16 bit wraps", SHOW + "uint16_t t;\nvoid k() { uint16_t i = 65530; uint8_t c; for (c = 0; c < 12; c++) { t += i; i++; } }\nvoid main() { k(); show(t); }\n")
case("signed 16 bit", SHOW + "int16_t t;\nvoid k() { int16_t i = -5; uint8_t c; for (c = 0; c < 12; c++) { t -= i; i += 3; } }\nvoid main() { k(); show(t); }\n")
case("pointer and 16 bit sum", SHOW + "uint8_t a[8];\nuint16_t sum(uint8_t* p, uint8_t n) { uint16_t s = 0; for (uint8_t i = 0; i < n; i++) s += p[i]; return s; }\n"
     "void main() { for (uint8_t i = 0; i < 8; i++) a[i] = i * 37; show(sum(a, 8)); }\n")
case("a hot 8 bit counter keeps its register", SHOW + "uint8_t tab[200];\nuint16_t chk() { uint16_t c = 1; for (uint8_t o = 0; o < 9; o++) for (uint8_t j = 0; j < 200; j++) c = ((c << 1) | (c >> 15)) ^ tab[j]; return c; }\n"
     "void main() { for (uint8_t i = 0; i < 200; i++) tab[i] = i * 7; show(chk()); }\n", "chk", hasnt=(r"INC \(IX\+3\)", r"LD A, \(IX\+3\)"))
case("copy of a register is read as the register", SHOW + "uint8_t add3(uint8_t a, uint8_t b, uint8_t c) { return a + b + c; }\nvoid main() { show(add3(1, 2, 3)); show(add3(200, 100, 55)); }\n", "add3",
     hasnt=(r"LD B, E",))
case("copies of each other do not swap forever", SHOW + "uint8_t out[4]; void put(uint8_t c) { out[0] = c; out[1] = c; }\nvoid main() { put(5); show(out[0] + out[1]); }\n", "put", hasnt=(r"\(IX\+",))
# ---- addresses in registers, label + constant, unreachable code
case("a register that holds _cnt is used", SHOW + "uint8_t cnt;\nvoid tick() { cnt++; if (cnt == 10) cnt = 0; }\nvoid main() { for (uint8_t i = 0; i < 23; i++) tick(); show(cnt); }\n", "tick",
     has=(r"LD A, \(HL\)", r"LD \(HL\), A"), hasnt=(r"\(_cnt\)",))
case("buf + 16 is one load", SHOW + "uint8_t buf[32];\nuint8_t rd(uint8_t* p) { return *p; }\nuint8_t two(uint8_t* a, uint8_t* b) { return *a + *b; }\n"
     "void main() { for (uint8_t i = 0; i < 32; i++) buf[i] = i * 3; show(rd(buf + 16)); show(two(buf + 3, buf + 20)); show(two(buf + 31, buf)); }\n", None,
     has=(r"LD (HL|DE), _buf\+16", r"LD HL, _buf\+3"), hasnt=(r"_buf\n\s+LD DE, 0x10\n\s+ADD HL, DE", r"INC HL\n.*INC HL", r"PUSH HL\n\s+POP DE"), levels=("-O1", "-O3"))
case("nothing after a tail call", SHOW + "uint8_t g;\nvoid f(uint8_t a) { g = a; }\nvoid h() { f(3); }\nvoid main() { h(); show(g); }\n", "h", has=(r"JP @f",), hasnt=(r"JP @f\n\s+RET",), levels=("-O3",))
shutil.rmtree(D, ignore_errors=True)
print("regalloc: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
