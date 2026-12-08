#!/usr/bin/env python3
"""volatile: every access of a volatile object happens, in the order written, at every -O level (no merged or dropped loads / stores,
no value kept in a register); the same accesses of a plain object may be optimised.
usage: tests/volatile.py"""
import os, re, subprocess, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = tempfile.mkdtemp(prefix="zazy-vol-")
bad = 0

def compile(src, level):
    open(D + "/v.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", level, "-o", D + "/v.z80", D + "/v.zz"], capture_output=True, text=True)
    if r.returncode: return None, r.stdout + r.stderr
    t = open(D + "/v.z80").read()
    return t[t.index("MAIN:"):], ""

def count(asm, pat): return len(re.findall(pat, asm, re.M))

def check(name, src, pat, want, levels=("-O0", "-O1", "-O2", "-O3"), exact=True):
    global bad
    for lv in levels:
        asm, err = compile(src, lv)
        if asm is None: bad += 1; print("FAIL %s %s: %s" % (name, lv, err.strip()[:200])); continue
        n = count(asm, pat)
        if n != want if exact else n < want:
            bad += 1; print("FAIL %s %s: %d x /%s/, wanted %s%d\n%s" % (name, lv, n, pat, "" if exact else ">= ", want, asm[:900]))

H = "volatile uint8_t port __at(0x7000);\nuint8_t plain __at(0x7002);\nvolatile uint16_t w16 __at(0x7010);\nstruct R { uint8_t a; volatile uint8_t b; };\n"
body = lambda b: H + "void main() {\n" + b + "\n}\n"

check("store then read back", body("port = 1; uint8_t a = port; plain = a;"), r"LD A, \(0x7000\)", 1)
check("three reads", body("uint8_t a = port; a = port; a = port; plain = a;"), r"LD A, \(0x7000\)", 3)
check("a discarded read", body("port;"), r"LD A, \(0x7000\)", 1)
check("a loop re-reads", body("while (!(port & 1)) {}"), r"LD A, \(0x7000\)", 1)
check("two stores", body("port = 1; port = 2;"), r"LD \(0x7000\), A", 2)
check("16 bit reads", body("uint16_t x = w16; x = w16; plain = (uint8_t)x;"), r"LD HL, \(0x7010\)", 2)
check("16 bit stores", body("w16 = 5; w16 = 6;"), r"LD \(0x7010\), HL", 2)
check("pointer to volatile", body("volatile uint8_t* p = (volatile uint8_t*)0x7001; *p = 3; *p = 4; uint8_t a = *p; a = *p; plain = a;"), r"LD \(HL\), [34]", 2)
check("pointer to volatile reads", body("volatile uint8_t* p = (volatile uint8_t*)0x7001; uint8_t a = *p; a = *p; plain = a;"), r"LD A, \(HL\)", 2)
check("volatile struct member", body("struct R* r = (struct R*)0x7020; r->b = 1; r->b = 2; uint8_t a = r->b; a = r->b; plain = a;"), r"LD \(HL\), [12]", 2)
check("++ and +=", body("port++; port += 2;"), r"INC \(HL\)|ADD A, 2", 2, exact=False)
check("a plain object may still be optimised", body("plain = 1; uint8_t a = plain; plain = a + 1;"), r"LD A, \(0x7002\)", 0, levels=("-O3",))
print("volatile: %s" % ("FAIL" if bad else "ok"))
raise SystemExit(1 if bad else 0)
