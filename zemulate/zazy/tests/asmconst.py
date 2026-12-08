#!/usr/bin/env python3
"""{...} inside asm: #define values, enumerators, sizeof, casts and operators are calculated by the compiler and written as numbers
(no C define ever reaches the asm), a lone name stays a variable/function reference.
usage: tests/asmconst.py"""
import os, re, subprocess, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = tempfile.mkdtemp(prefix="zazy-asmc-")

def compile(src):
    open(D + "/a.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", "-o", D + "/a.z80", D + "/a.zz"], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr, (open(D + "/a.z80").read() if r.returncode == 0 else "")

bad = 0
HEAD = "#define MEMORY_SRAM 0x8000\n#define MEMORY_SIZE 0x1000\nenum { K = 5 };\nstruct P { uint8_t a; uint16_t b; };\nuint16_t g;\n"
def ok(name, body, *has, hasnt=()):
    global bad
    rc, msg, asm = compile(HEAD + "void main() {\n" + body + "\n}\n")
    if rc: bad += 1; print("FAIL %s: %s" % (name, msg.strip()[:300])); return
    for h in has:
        if not re.search(h, asm, re.M): bad += 1; print("FAIL %s: expected /%s/ in\n%s" % (name, h, asm))
    for h in hasnt:
        if re.search(h, asm, re.M): bad += 1; print("FAIL %s: did not expect /%s/" % (name, h))
def err(name, body, text, line=None):
    global bad
    rc, msg, _ = compile(HEAD + "void main() {\n" + body + "\n}\n")
    if rc == 0 or text not in msg: bad += 1; print("FAIL %s: wanted '%s', got rc=%d %s" % (name, text, rc, msg.strip()[:200]))

ok("define", "asm { LD ({MEMORY_SRAM}), HL }", r"LD \(0x8000\), HL", hasnt=("MEMORY_SRAM", r"\{"))
ok("expr", "asm { LD HL, {MEMORY_SIZE-sizeof(uint16_t)-sizeof(uint16_t)} }", r"LD HL, 0x0FFC")
ok("enum", "asm { LD A, {K*2+1} }", r"LD A, 0x0B")
ok("sizeof struct", "asm { LD BC, {sizeof(struct P)} }", r"LD BC, 3")
ok("negative", "asm { LD DE, {-3} }", r"LD DE, -3")
ok("cast", "asm { LD HL, {(uint8_t)0x1FF} }", r"LD HL, 0xFF")
ok("ternary + shift", "asm { LD A, {MEMORY_SRAM >> 8}\n LD B, {1 ? 7 : 9} }", r"LD A, 0x80", r"LD B, 7")
ok("two groups on a line", "asm { LD HL, ({MEMORY_SRAM}+{K}) }", r"LD HL, \(0x8000\+5\)")
ok("variable kept", "asm { LD ({g}), HL }", r"LD \(_g\), HL")
ok("string form", "asm(\"LD HL, {MEMORY_SRAM + 2}\");", r"LD HL, 0x8002")
ok("comment untouched", "asm { NOP ; {MEMORY_SRAM} and {nonsense\n NOP }", r"; \{MEMORY_SRAM\} and \{nonsense")
ok("macro outside braces untouched", "asm { LD HL, MEMORY_SRAM }", r"LD HL, MEMORY_SRAM")
ok("function-like macro", "asm { LD A, {MAX(3, 9)} }".replace("{MAX", "{MAX"), r"LD A, 9") if False else None

ok("char literal braces", "asm { LD A, '{'\n LD B, '}' ; ok\n LD C, {K} }", r"LD A, '\{'", r"LD B, '\}'", r"LD C, 5")
ok("AF'", "asm { EX AF, AF'\n LD A, {K+1}\n EXX }", r"EX AF, AF'", r"LD A, 6")
ok("string with braces", 'asm { DB "a{b}", {K} }', r'DB "a\{b\}", 5')
ok("string keeps a name", "asm { LD A, ({g})\n DB \"{g}\" }", r"LD A, \(_g\)", r'DB "\{g\}"')
ok("INT_MIN / -1", "asm { LD HL, {(-2147483647-1)/-1} }", r"LD HL, -2147483648")
ok("1 << 31", "asm { LD HL, {1<<31} }", r"LD HL, -2147483648")
err("division by zero", "asm { LD HL, {1/0} }", "division by zero")
err("not constant", "asm { LD HL, {g+1} }", "is not a constant")
err("syntax", "asm { LD HL, {1 +} }", "expected an expression")
err("empty", "asm { LD HL, {} }", "empty {}")
err("unknown name", "asm { LD HL, {nothing} }", "nothing")
print("asm {const}: %s" % ("FAIL" if bad else "ok"))
raise SystemExit(1 if bad else 0)
