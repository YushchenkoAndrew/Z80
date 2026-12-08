#!/usr/bin/env python3
"""-O3: globals kept in a local (a register) while a loop runs, and a pair kept in HL (accumulators, walking pointers); what must be left alone.
Every program must behave like -O0 at every level.   usage: tests/promote.py"""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
D = tempfile.mkdtemp(prefix="zazy-pr-")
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


# ---- a global in a register for the length of a loop
case("while (n) { x ^= 1; n--; }", SHOW + "uint8_t x;\nvoid w(uint8_t n) { while (n) { x ^= 1; n--; } }\nvoid main() { x = 3; w(200); show(x); w(0); w(1); show(x); }\n", "w", hasnt=(r"XOR 1\n\s*LD \(_x\), A",))
case("accumulate 16 bit", SHOW + "uint16_t big;\nvoid sm() { for (uint16_t i = 0; i < 1000; i++) big += i; }\nvoid main() { big = 5; sm(); show(big); }\n", "sm", has=(r"@sm__L0b:\n\s*ADD HL, BC\n\s*INC BC",))
case("read only", SHOW + "uint8_t k;\nuint16_t f() { uint16_t s = 0; for (uint8_t i = 0; i < 50; i++) s += k + i; return s; }\nvoid main() { k = 7; show(f()); }\n", "f", hasnt=(r"LD A, \(_k\)\n(.*\n){0,6}\s*JR C",))
case("two globals", SHOW + "uint8_t a; uint16_t b;\nvoid f(uint8_t n) { while (n--) { a += 3; b += a; } }\nvoid main() { a = 1; b = 2; f(100); show(a); show(b); }\n")
case("nested loops", SHOW + "uint16_t t;\nvoid f() { for (uint8_t i = 0; i < 10; i++) for (uint8_t j = 0; j < 10; j++) t += i * j; }\nvoid main() { f(); show(t); }\n")
case("do while", SHOW + "uint8_t c;\nvoid f(uint8_t n) { do { c += n; } while (--n); }\nvoid main() { f(10); show(c); }\n")
case("a loop that does not run", SHOW + "uint8_t x = 9;\nvoid w(uint8_t n) { while (n) { x ^= 1; n--; } }\nvoid main() { w(0); show(x); }\n")
case("break stores the value", SHOW + "uint8_t x;\nvoid f() { for (uint8_t i = 0; i < 50; i++) { x += 3; if (x > 100) break; } }\nvoid main() { f(); show(x); }\n")
case("continue", SHOW + "uint8_t x;\nvoid f() { for (uint8_t i = 0; i < 50; i++) { if (i & 1) continue; x += i; } }\nvoid main() { f(); show(x); }\n")
case("a pointer global", SHOW + "uint8_t buf[8]; uint8_t* gp;\nvoid f() { for (uint8_t i = 0; i < 8; i++) { *gp = i + 1; gp++; } }\nvoid main() { gp = buf; f(); uint16_t s = 0; for (uint8_t i = 0; i < 8; i++) s = s * 3 + buf[i]; show(s); show(gp - buf); }\n")
case("a global in the condition", SHOW + "uint8_t n; uint16_t s;\nvoid f() { while (n < 20) { n += 3; s += n; } }\nvoid main() { f(); show(n); show(s); }\n")
case("a struct member is not a scalar variable", SHOW + "struct S { uint8_t a; uint8_t b; };\nstruct S st;\nvoid f() { for (uint8_t i = 0; i < 10; i++) { st.a += i; st.b ^= st.a; } }\nvoid main() { f(); show(st.a * 256 + st.b); }\n")
case("an array element", SHOW + "uint8_t arr[4];\nvoid f() { for (uint8_t i = 0; i < 10; i++) { arr[i & 3] += i; } }\nvoid main() { f(); show(arr[0] * 256 + arr[1]); show(arr[2] * 256 + arr[3]); }\n")
# must stay in memory
case("a call in the loop may change it", SHOW + "uint8_t x;\nvoid bump() { x += 10; }\nvoid f() { for (uint8_t i = 0; i < 5; i++) { x += 1; bump(); } }\nvoid main() { f(); show(x); }\n", "f", has=(r"LD \(_x\), A",))
case("its address is taken", SHOW + "uint8_t x;\nuint8_t* px;\nvoid f() { for (uint8_t i = 0; i < 5; i++) { x += 1; *px += 10; } }\nvoid main() { px = &x; f(); show(x); }\n", "f", has=(r"LD \(_x\), A",))
case("volatile", SHOW + "volatile uint8_t x;\nvoid f() { for (uint8_t i = 0; i < 5; i++) { x += 1; x += 2; } }\nvoid main() { f(); show(x); }\n", "f", has=(r"LD \(_x\), A",))
case("an interrupt handler uses it", SHOW + "uint8_t tick;\nvoid f() { for (uint8_t i = 0; i < 5; i++) { tick += 1; tick += 2; } }\ninterrupt void isr() { tick++; }\nvoid main() { f(); show(tick); }\n", "f", has=(r"LD \(_tick\), A",))
case("asm names it", SHOW + "uint8_t x;\nvoid f() { for (uint8_t i = 0; i < 5; i++) { x += 1; x += 2; } }\nvoid g() { asm { LD A, (_x)\n INC A\n LD (_x), A } }\nvoid main() { f(); g(); show(x); }\n", "f", has=(r"LD \(_x\), A",))
case("a local of the same name", SHOW + "uint8_t x;\nvoid f() { uint8_t x = 1; for (uint8_t i = 0; i < 5; i++) x += 2; show(x); }\nvoid main() { x = 40; f(); show(x); }\n")
case("a return in the loop", SHOW + "uint8_t x;\nuint8_t f() { for (uint8_t i = 0; i < 50; i++) { x += 3; if (x > 100) return i; } return 99; }\nvoid main() { show(f()); show(x); }\n", "f", has=(r"LD \(_x\), A",))
case("a loop inside the switch", SHOW + "uint8_t x;\nvoid f(uint8_t k) { switch (k) { case 1: for (uint8_t i = 0; i < 5; i++) x += 2; break; case 2: x = 9; break; } }\nvoid main() { f(1); f(2); f(1); show(x); }\n")
# ---- a pair kept in HL
case("pointer walk through a struct", SHOW + "struct P { uint8_t x; uint8_t y; uint16_t w; };\nstruct P pts[8];\nvoid mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += 1; pts[i].y += pts[i].x; } }\nvoid main() { for (uint8_t k = 0; k < 3; k++) mv(); uint16_t s = 0; for (uint8_t i = 0; i < 8; i++) s = s * 5 + pts[i].x + pts[i].y; show(s); }\n", "mv", hasnt=(r"INC DE", r"LD L, E"))
case("pointer walk, wide struct", SHOW + "struct P { uint8_t x; uint8_t y; uint16_t w; uint16_t v; };\nstruct P pts[8];\nvoid mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += i; pts[i].w += pts[i].x; pts[i].v = pts[i].w ^ pts[i].v; } }\nvoid main() { for (uint8_t k = 0; k < 3; k++) mv(); uint16_t s = 0; for (uint8_t i = 0; i < 8; i++) s = s * 5 + pts[i].x + pts[i].w + pts[i].v; show(s); }\n", "mv")
case("an accumulator in a pair", SHOW + "uint16_t f(uint16_t n) { uint16_t s = 0; for (uint16_t i = 0; i < n; i++) s += i * 3; return s; }\nvoid main() { show(f(0)); show(f(1)); show(f(300)); }\n", "f")
case("the pair is used after the loop", SHOW + "uint16_t f(uint8_t n) { uint16_t s = 1; for (uint8_t i = 0; i < n; i++) s += s + i; show(s); return s + 1; }\nvoid main() { show(f(0)); show(f(5)); show(f(12)); }\n", "f")
case("a pointer used after the loop", SHOW + "uint8_t a[16];\nuint8_t* f() { uint8_t* p = a; for (uint8_t i = 0; i < 9; i++) { *p = i + 1; p++; } return p; }\nvoid main() { uint8_t* e = f(); show(e - a); show(a[8] * 256 + a[0]); }\n", "f")
# ---- profitability: a promotion that makes the loop slower is not done (the 16 bit copy has no register pair left: C + a stack slot + a frame)
def tstates(src, lvl):
    open(D + "/r.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", lvl, "-o", D + "/r.z80", D + "/r.zz"], capture_output=True, text=True)
    if r.returncode: return None
    subprocess.run([ASM, "r.z80", "r.bin", "r.sym"], cwd=D, check=True, capture_output=True)
    o = subprocess.run([os.path.join(ROOT, "tools", "z80run"), D + "/r.bin"], capture_output=True, text=True)
    m = re.search(r"t=(\d+)", o.stdout + o.stderr)
    return int(m.group(1)) if m else None
def faster(name, src, fn=None, has=(), hasnt=()):
    """-O3 must be no slower than -O2 (same loop code, the global is accessed directly there: no promotion below -O3)"""
    global bad
    case(name, src, fn, has=has, hasnt=hasnt)
    t3, t2 = tstates(src, "-O3"), tstates(src, "-O2")
    if t3 is None or t2 is None or t3 > t2: bad += 1; print("FAIL %s: -O3 takes %s T-states, -O2 %s" % (name, t3, t2))
ACC = "uint16_t total; uint8_t buf[64];\nvoid f() { for (uint8_t i = 0; i < 64; i++) total += buf[i]; }\nvoid main() { for (uint8_t k = 0; k < 64; k++) buf[k] = k * 7; f(); f(); show(total); }\n"
faster("accumulator without a free register pair", SHOW + ACC, "f", has=(r"LD DE, \(_total\)", r"LD \(_total\), HL"), hasnt=(r"PUSH IX", r"\(IX\+"))
faster("accumulator that pays", SHOW + "uint16_t big;\nvoid sm() { for (uint16_t i = 0; i < 1000; i++) big += i; }\nvoid main() { big = 5; sm(); show(big); }\n", "sm", has=(r"ADD HL, BC\n\s*INC BC",))
faster("one loop pays, the other does not", SHOW + "uint16_t total, big; uint8_t buf[64];\nvoid f() { for (uint16_t i = 0; i < 1000; i++) big += i; for (uint8_t i = 0; i < 64; i++) total += buf[i]; }\nvoid main() { for (uint8_t k = 0; k < 64; k++) buf[k] = k * 7; f(); show(big); show(total); }\n", "f")
# a walking pointer (-O2 and up: `buf[i]` in a counted loop becomes `*p++`) that finds no register pair lives in the frame and costs more than the index
WALK = "uint8_t ticks;\nuint8_t zero() { return 0; }\nvoid busy() { uint8_t buf[3]; for (uint8_t i = 0; i < 3; i++) buf[i] = i * 2; ticks += buf[2] + zero(); }\nvoid main() { busy(); busy(); show(ticks); }\n"
case("a walking pointer without a register pair", SHOW + WALK, "busy", hasnt=(r"POP HL\n\s*LD \(IX\+\d+\), L", r"INC HL\n\s*LD \(IX\+\d+\), L"), only=("-O2", "-O3"))
case("a walking pointer that pays", SHOW + "uint8_t a[32]; uint8_t s;\nvoid f() { for (uint8_t i = 0; i < 32; i++) a[i] = i + s; }\nvoid main() { s = 3; f(); show(a[31] * 256 + a[0]); }\n", "f", has=(r"INC (HL|DE)",), only=("-O2", "-O3"))
shutil.rmtree(D, ignore_errors=True)
print("promote: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
