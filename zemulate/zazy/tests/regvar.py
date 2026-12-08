#!/usr/bin/env python3
"""#pragma reg: what is accepted, which error a wrong use gets, and what the code looks like (no execution here,
tests/cases/29..32_regvar_*.zz run it and tests/fuzz.py --reg / tests/fuzzflow.py --reg compare it with variables in RAM).
usage: tests/regvar.py"""
import os, re, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = tempfile.mkdtemp(prefix="zazy-reg-")

def compile(src, *flags):
    open(D + "/r.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", *flags, "-o", D + "/r.z80", D + "/r.zz"], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr, (open(D + "/r.z80").read() if r.returncode == 0 else "")

bad = 0
def expect_error(name, src, text):
    global bad
    rc, msg, _ = compile(src)
    if rc == 0 or text not in msg: bad += 1; print("FAIL %s: wanted an error with '%s', got rc=%d %s" % (name, text, rc, msg.strip()[:200]))

def expect_ok(name, src, *flags, has=(), hasnt=()):
    global bad
    rc, msg, asm = compile(src, *flags)
    if rc: bad += 1; print("FAIL %s: %s" % (name, msg.strip()[:300])); return
    for h in has:
        if not re.search(h, asm, re.M): bad += 1; print("FAIL %s: expected /%s/ in the code" % (name, h))
    for h in hasnt:
        if re.search(h, asm, re.M): bad += 1; print("FAIL %s: did not expect /%s/ in the code" % (name, h))

# ---- the registers that cannot hold a variable, each with its reason
for r, why in (("HL", "working registers"), ("DE", "working registers"), ("BC", "working registers"), ("A", "working registers"), ("L", "working registers"),
               ("IX", "frame pointer"), ("IXL", "frame pointer"), ("SP", "cannot hold"), ("A'", "EX AF,AF'"), ("AF", "working registers"), ("FOO", "unknown register")):
    expect_error("reg " + r, "#pragma reg %s\nuint16_t v;\nvoid main() {}\n" % r, why)
expect_error("no register", "#pragma reg\nuint16_t v;\nvoid main() {}\n", "needs one register")

# ---- what the variable may be
expect_error("8 bit in IY", "#pragma reg IY\nuint8_t v;\nvoid main() {}\n", "register IY holds 16 bits")
expect_error("16 bit in IYL", "#pragma reg IYL\nuint16_t v;\nvoid main() {}\n", "holds 8 bits")
expect_error("float24", "#pragma reg IY\nfloat_24t v;\nvoid main() {}\n", "does not fit")
expect_error("array", "#pragma reg IY\nuint8_t v[2];\nvoid main() {}\n", "array")
expect_error("struct", "#pragma reg IY\nstruct S { uint8_t a; } v;\nvoid main() {}\n", "struct")
expect_error("const", "#pragma reg IY\nconst uint16_t v = 1;\nvoid main() {}\n", "const")
expect_error("extern", "#pragma reg IY\nextern uint16_t v;\nvoid main() {}\n", "extern")
expect_error("address", "#pragma reg IY\nuint16_t v;\nvoid main() { uint16_t* p = &v; }\n", "cannot take the address")
expect_error("two names", "#pragma reg IY\nuint16_t a, b;\nvoid main() {}\n", "one variable")
expect_error("function", "#pragma reg IY\nvoid f() {}\nvoid main() {}\n", "is a function")
expect_error("local", "void main() {\n#pragma reg IY\n uint16_t v; }\n", "only allowed in front of a global")
expect_error("asm in between", "#pragma reg IY\nasm { NOP }\nuint16_t v;\nvoid main() {}\n", "must be followed by a global variable")
expect_error("IY twice", "#pragma reg IY\nuint16_t a;\n#pragma reg IY\nuint16_t b;\nvoid main() {}\n", "already used by 'a'")
expect_error("IY and IYL", "#pragma reg IY\nuint16_t a;\n#pragma reg IYL\nuint8_t b;\nvoid main() {}\n", "already used by 'a'")
expect_error("IYL and IY", "#pragma reg IYL\nuint8_t b;\n#pragma reg IY\nuint16_t a;\nvoid main() {}\n", "already used by 'b'")
expect_error("8 bit in BC'", "#pragma reg BC'\nuint8_t v;\nvoid main() {}\n", "register BC' holds 16 bits: use B' or C'")
expect_error("16 bit in D'", "#pragma reg D'\nuint16_t v;\nvoid main() {}\n", "holds 8 bits: use DE'")
expect_error("BC' twice", "#pragma reg BC'\nuint16_t a;\n#pragma reg BC'\nuint16_t b;\nvoid main() {}\n", "already used by 'a'")
expect_error("BC' and C'", "#pragma reg BC'\nuint16_t a;\n#pragma reg C'\nuint8_t b;\nvoid main() {}\n", "already used by 'a'")
expect_error("B' and BC'", "#pragma reg B'\nuint8_t b;\n#pragma reg BC'\nuint16_t a;\nvoid main() {}\n", "already used by 'b'")
expect_error("address of BC'", "#pragma reg BC'\nuint16_t v;\nvoid main() { uint16_t* p = &v; }\n", "cannot take the address")
expect_error("shadow in an interrupt", "#pragma reg BC'\nuint16_t v;\ninterrupt void isr() { v++; }\nvoid main() { }\n", "interrupt handler")
expect_error("shadow below an interrupt", "#pragma reg BC'\nuint16_t v;\nvoid f() { v++; }\ninterrupt void isr() { f(); }\nvoid main() { }\n", "called from the interrupt handler 'isr'")
expect_error("asm {half}", "#pragma reg IYL\nuint8_t b;\nvoid main() { asm { LD A, {b} } }\n", "lives in IYL")

# ---- accepted, and what comes out
expect_ok("pointer in IY", "struct B { uint16_t n; uint8_t t; };\n#pragma reg IY\nstruct B* p = (struct B*)0x8100;\nuint8_t g;\nvoid main() { p->t = 3; g = p->t; p++; }\n",
          has=(r"^  LD \(IY\+2\), 3$", r"^  LD A, \(IY\+2\)$", r"^  LD IY, 0x8100\b", r"^  INC IY$|^  ADD IY, DE$"), hasnt=(r"^_p EQU", r"\bZZ_DATA_IMG"))
expect_ok("BC' and DE' and halves", "#pragma reg BC'\nuint16_t a;\n#pragma reg D'\nuint8_t b;\n#pragma reg E'\nuint8_t c;\nvoid main() { a = 7; b = 2; c = b + 1; a++; }\n",
          has=(r"^  EXX\b", r"^  LD BC, 7$", r"^  LD D, 2$", r"^  INC BC$"), hasnt=(r"~",))
expect_ok("the interrupt of an unrelated handler is fine", "#pragma reg BC'\nuint16_t v;\nuint8_t t;\ninterrupt void isr() { t++; }\nvoid main() { v = 1; }\n")
expect_ok("lower case", "#pragma reg iy\nuint16_t v;\nvoid main() { v = 5; }\n", has=(r"^  LD IY, 5$",))
expect_ok("IYL and IYH", "#pragma reg IYL\nuint8_t a;\n#pragma reg IYH\nuint8_t b;\nvoid main() { a = 1; b = a; a++; }\n",
          has=(r"DB 0xFD, 0x2E, 1\b", r"DB 0xFD, 0x67\b", r"DB 0xFD, 0x2C\b"), hasnt=(r"^\s+(LD|INC|DEC|ADD)\b[^;\n]*\bIY[HL]\b",))
expect_ok("no RAM, no heap call", "#pragma reg IY\nuint16_t v;\nvoid main() { v = 1; }\n", "--heap", has=(r"@ZZ_INIT:",), hasnt=(r"_MALLOC", r"@MINIT"))
expect_ok("clobber(IY) is saved", "extern void f(void) asm(\"@F\", clobber(IY));\n#pragma reg IY\nuint16_t v;\nvoid main() { f(); }\n",
          has=(r"^  PUSH IY\n  CALL @F\n  POP IY$",))
expect_ok("no save without a variable in IY", "extern void f(void) asm(\"@F\", clobber(IY));\nvoid main() { f(); }\n", hasnt=(r"PUSH IY",))
expect_ok("interrupt does not save IY", "#pragma reg IY\nuint16_t v;\ninterrupt void h() { v++; }\nvoid main() {}\n", hasnt=(r"PUSH IY",))
expect_ok("indirect call through IX", "#pragma reg IY\nuint16_t v;\nvoid (*fp)(void);\nvoid main() { fp(); }\n", has=(r"CALL @ZZ_ICALLX", r"^@ZZ_ICALLX:\n  JP \(IX\)"), hasnt=(r"@ZZ_ICALL\b.*\n.*IY",))
expect_ok("indirect call without a variable keeps IY", "void (*fp)(void);\nvoid main() { fp(); }\n", has=(r"LD IY, \(_fp\)", r"CALL @ZZ_ICALL$"))
print("regvar: %d problem(s)" % bad)
sys.exit(1 if bad else 0)
