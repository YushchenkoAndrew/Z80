#!/usr/bin/env python3
"""Programs the float types must reject (with this message) or accept: python3 tests/floaterr.py"""
import os, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY = os.path.join(ROOT, "zazy")

BAD = [
    ("float_24t a; a = a % 2.0;",                 "not defined for float"),
    ("float_24t a; a = a & 1;",                   "not defined for float"),
    ("float_16t a; a = a << 1;",                  "not defined for float"),
    ("float_24t a; a++;",                         "not defined for float_24t"),
    ("float_16t a; --a;",                         "not defined for float_16t"),
    ("float_24t a; a = ~a;",                      "not defined for float_24t"),
    ("float_24t a; uint8_t* p = a;",              "cannot convert"),
    ("float_24t a; a = (float_24t)(uint8_t*)0;",  "cannot cast"),
    ("float_24t a; switch (a) { default: ; }",    "switch needs an integer"),
    ("float_24t a; uint8_t m[3]; a = m[a];",      "not an integer"),
    ("@float_24t f(uint8_t a, float_24t b, float_24t c) { return b; }", "float_24t parameter"),
    ("@float_24t f(uint8_t a, uint8_t b, float_24t c) { return c; }",   "float_24t parameter"),
    ("@float_24t f(float_24t a, float_24t b, uint8_t c) { return a; }", "no register"),
    ("@extern float_24t f(float_24t a) asm(\"@X\", in(HL));",           "cannot be listed in in("),
    ("float_24t a = 1e30;",                       None),            # too big is infinity, fine for float_24t? (2^64 range)
    ("float_24t a = 1.5 + ;",                     "expected"),
]
GOOD = [
    "float_24t a = 1.5; float_16t b = a; float_24t c = b; a = c * 2 + 1;",
    "float_24t a[2] = { 1, 2.5 }; uint8_t n = (uint8_t)a[1];",
    "float_16t a = .5; float_16t b = 5.0e1h; float_24t c = 1.5f;",
    "float_24t a = 2; uint8_t b = 3; a = b / a; b = a;",
    "float_24t a = 1e3; float_24t b = 1.25e-2; a = -a + +b;",
    "struct S { float_16t h; float_24t f; uint8_t t; } s; s.f = s.h; s.t = (uint8_t)s.f;",
    "float_24t a; if (a && !a || a < 1) a = 0;",
]

def compile(prog):
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, "t.zz")
        open(src, "w").write(prog + "\nvoid main() {}\n" if "main" not in prog else prog)
        r = subprocess.run([ZAZY, "--bare", "-o", os.path.join(d, "t.z80"), src], capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr

def main():
    bad = 0
    for body, msg in BAD:
        if msg is None: continue
        prog = body[1:] if body.startswith("@") else "void t() { %s }\n" % body
        rc, out = compile(prog)
        if rc == 0 or msg not in out:
            bad += 1; print("FAIL (should be rejected with '%s'): %s\n   -> rc=%d %s" % (msg, body, rc, out.strip()[:200]))
    for body in GOOD:
        prog = "void t() { %s }\n" % body
        rc, out = compile(prog)
        if rc != 0:
            bad += 1; print("FAIL (should compile): %s\n   -> %s" % (body, out.strip()[:300]))
    print("floaterr: %d bad" % bad if bad else "floaterr: all %d programs behave" % (len(BAD) - 1 + len(GOOD)))
    return bad

if __name__ == "__main__": sys.exit(1 if main() else 0)
