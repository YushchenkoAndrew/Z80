#!/usr/bin/env python3
"""Checks of the language features that are about what the compiler writes / refuses (tests/cases run the rest):
`inline` / `static` / `static inline`, `#pragma used`, `union`, designated initializers, bit-fields, `--map`.
usage: tests/features.py"""
import os, re, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = tempfile.mkdtemp(prefix="zazy-feat-")
bad = 0

def compile(src, *flags):
    open(D + "/f.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", *flags, "-o", D + "/f.z80", D + "/f.zz"], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr, (open(D + "/f.z80").read() if r.returncode == 0 else "")

def error(name, src, text, *flags):
    global bad
    rc, msg, _ = compile(src, *flags)
    if rc == 0 or text not in msg: bad += 1; print("FAIL %s: wanted an error with '%s', got rc=%d %s" % (name, text, rc, msg.strip()[:200]))

def ok(name, src, *flags, has=(), hasnt=()):
    global bad
    rc, msg, asm = compile(src, *flags)
    if rc: bad += 1; print("FAIL %s: %s" % (name, msg.strip()[:300])); return
    for h in has:
        if not re.search(h, asm, re.M): bad += 1; print("FAIL %s: expected /%s/ in the code" % (name, h))
    for h in hasnt:
        if re.search(h, asm, re.M): bad += 1; print("FAIL %s: did not expect /%s/ in the code" % (name, h))

# ---- inline / static
SQ = "uint8_t g;\n%s uint8_t sq(uint8_t x) { return x * x; }\nvoid main() { g = sq(g); }\n"
ok("inline has no call", SQ % "inline", "-O1", has=(r"^MAIN:",), hasnt=(r"CALL @sq", r"^@sq:"))
ok("a plain function is a call", SQ % "", "-O1", has=(r"CALL @sq", r"^@sq:"))
ok("static inline has no call", SQ % "static inline", "-O1", hasnt=(r"CALL @sq", r"^@sq:"))
ok("unused static is dropped even at -O0", "static uint8_t unused(uint8_t x) { return x + 1; }\nvoid main() { }\n", "-O0", hasnt=(r"unused",))
ok("used static is kept", "static uint8_t f(uint8_t x) { return x + 1; }\nuint8_t g;\nvoid main() { g = f(g); }\n", "-O0", has=(r"^@f:",))
ok("a body with statements stays a call", "uint8_t g;\ninline uint8_t f(uint8_t x) { uint8_t t = x + 1; return t; }\nvoid main() { g = f(g); }\n", "-O1", has=(r"CALL @f",))
ok("recursion stays a call", "uint8_t g;\ninline uint8_t f(uint8_t n) { return n ? f(n - 1) : 0; }\nvoid main() { g = f(g); }\n", "-O1", has=(r"CALL @f",))
ok("inline function whose address is taken exists", "uint8_t g;\ninline uint8_t f(uint8_t x) { return x + 1; }\nuint8_t (*fp)(uint8_t);\nvoid main() { fp = f; g = f(g); }\n", "-O1", has=(r"^@f:",))
error("static twice with different types", "static uint8_t f(uint8_t x);\nuint16_t f(uint8_t x) { return x; }\nvoid main() {}\n", "conflicting types")

# ---- static is private to the file that declares it
def multi(name, files, text=None, has=(), hasnt=()):
    """files: name -> source (main.zz is compiled, the others are #included); text: the error that is wanted, None = it must compile"""
    global bad
    for fname, src in files.items(): open(os.path.join(D, fname), "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", "-o", D + "/m.z80", D + "/main.zz"], capture_output=True, text=True)
    msg = r.stdout + r.stderr
    if text is not None:
        if r.returncode == 0 or text not in msg: bad += 1; print("FAIL %s: wanted an error with '%s', got rc=%d %s" % (name, text, r.returncode, msg.strip()[:200]))
        return
    if r.returncode: bad += 1; print("FAIL %s: %s" % (name, msg.strip()[:300])); return
    asm = open(D + "/m.z80").read()
    for h in has:
        if not re.search(h, asm, re.M): bad += 1; print("FAIL %s: expected /%s/ in the code" % (name, h))
    for h in hasnt:
        if re.search(h, asm, re.M): bad += 1; print("FAIL %s: did not expect /%s/ in the code" % (name, h))
A = 'static uint8_t cnt;\nstatic uint8_t helper(uint8_t x) { return x + 1; }\nuint8_t pubA(uint8_t x) { cnt++; return helper(x); }\n'
multi("a static function of another file", {"a.zz": A, "main.zz": '#include "a.zz"\nvoid main() { uint8_t r = helper(3); }\n'}, "'helper' is static in")
multi("a static global of another file", {"a.zz": A, "main.zz": '#include "a.zz"\nvoid main() { cnt = 2; }\n'}, "'cnt' is static in")
multi("a static in a header is private too", {"h.zh": "static uint8_t k(uint8_t x) { return x; }\n", "main.zz": '#include "h.zh"\nvoid main() { uint8_t r = k(1); }\n'}, "'k' is static in")
multi("a prototype does not reach a static of another file", {"a.zz": A, "main.zz": '#include "a.zz"\nuint8_t helper(uint8_t x);\nvoid main() { uint8_t r = helper(3); }\n'}, "never defined")
multi("a static of the same name in the other file", {"a.zz": A, "b.zz": A.replace("pubA", "pubB").replace("x + 1", "x + 2"), "main.zz": '#include "a.zz"\n#include "b.zz"\nvoid main() { pubA(1); pubB(1); }\n'},
      has=(r"^@helper_s1:", r"^@helper_s2:", r"^_cnt_s1 EQU", r"^_cnt_s2 EQU"))
multi("no suffix without a clash", {"a.zz": A, "main.zz": '#include "a.zz"\nvoid main() { pubA(1); }\n'}, has=(r"^@helper:", r"^_cnt EQU"), hasnt=(r"_s1",))
multi("a static and a program wide function of the same name", {"a.zz": "static uint8_t f(uint8_t x) { return x + 1; }\nuint8_t pubA(uint8_t x) { return f(x); }\n", "b.zz": "uint8_t f(uint8_t x) { return x + 2; }\n", "main.zz": '#include "a.zz"\n#include "b.zz"\nuint8_t g;\nvoid main() { g = pubA(1) + f(1); }\n'},
      has=(r"^@f_s1:", r"^@f:"))
multi("static after a non-static one in the same file", {"main.zz": "uint8_t f(uint8_t x);\nstatic uint8_t f(uint8_t x) { return x; }\nvoid main() {}\n"}, "follows a non-static")
multi("non-static after a static one keeps it private", {"a.zz": "static uint8_t f(uint8_t x);\nuint8_t f(uint8_t x) { return x + 1; }\nuint8_t pubA(uint8_t x) { return f(x); }\n", "main.zz": '#include "a.zz"\nvoid main() { uint8_t r = f(1); }\n'}, "'f' is static in")
multi("an inline function that names a static of its file is called from another file", {"a.zz": "static uint8_t t(uint8_t x) { return x * 2; }\ninline uint8_t u(uint8_t x) { return t(x); }\n", "main.zz": '#include "a.zz"\nuint8_t g;\nvoid main() { g = u(g); }\n'}, has=(r"CALL @u", r"^@u:"))

# ---- #pragma used
USED = "%suint8_t helper(uint8_t x) { return x + 1; }\nvoid main() { }\n"
ok("dead function is removed at -O1", USED % "", "-O1", hasnt=(r"^@helper:",))
ok("#pragma used keeps it", USED % "#pragma used\n", "-O1", has=(r"^@helper:",))
error("the old `used` keyword", "used uint8_t helper(uint8_t x) { return x; }\nvoid main() {}\n", "#pragma used")
error("#pragma used with an argument", "#pragma used foo\nvoid f() {}\nvoid main() {}\n", "takes no argument")
error("#pragma used before a variable", "#pragma used\nuint8_t v;\nvoid main() {}\n", "function")

# ---- union
ok("union size is the largest member", "union U { uint8_t a; uint16_t b; uint8_t c[5]; };\nuint8_t g;\nvoid main() { g = sizeof(union U); }\n", has=(r"LD A, 5\b",))
ok("anonymous union in a struct", "struct T { uint8_t t; union { uint8_t lo; uint16_t w; }; uint8_t e; };\nuint8_t g;\nvoid main() { struct T x; x.w = 5; g = x.lo + sizeof(struct T); }\n")
error("struct tag used as union", "struct S { uint8_t a; };\nunion S u;\nvoid main() {}\n", "is a struct, not a union")
error("union too many initializers", "union U { uint8_t a; uint8_t b; };\nunion U u = { 1, 2 };\nvoid main() {}\n", "too many initializers")
error("empty union", "union U { };\nvoid main() {}\n", "empty union")
error("duplicate member through an unnamed union", "struct S { uint8_t a; union { uint8_t a; uint8_t b; }; };\nvoid main() {}\n", "duplicate member 'a'")

# ---- designated initializers
error("unknown member", "struct S { uint8_t a; };\nstruct S s = { .zz = 1 };\nvoid main() {}\n", "has no member 'zz'")
error("index out of range", "uint8_t a[2] = { [2] = 1 };\nvoid main() {}\n", "out of range")
error("index in a struct", "struct S { uint8_t a; };\nstruct S s = { [0] = 1 };\nvoid main() {}\n", "'[index]' designator in a struct")
error("member in an array", "uint8_t a[2] = { .x = 1 };\nvoid main() {}\n", "designator in an array")
error("missing =", "struct S { uint8_t a; };\nstruct S s = { .a 1 };\nvoid main() {}\n", "'='")
error("non constant global", "uint8_t v;\nstruct S { uint8_t a; };\nstruct S s = { .a = v };\nvoid main() {}\n", "constant")
ok("array size from the highest designator", "uint8_t a[] = { [4] = 1 };\nuint8_t g;\nvoid main() { g = sizeof(a); }\n", has=(r"LD A, 5\b",))
ok("a gap is one memset", "uint8_t a[100] = { [99] = 1 };\nvoid main() { uint8_t l[100] = { [90] = 1 }; a[1] = l[2]; }\n", has=(r"@ZZ_MEMSET",))

# ---- bit-fields
error("too wide", "struct S { uint8_t a : 9; };\nvoid main() {}\n", "does not fit")
error("float bit-field", "struct S { float_16t a : 3; };\nvoid main() {}\n", "needs an integer type")
error("zero width named", "struct S { uint8_t a : 0; };\nvoid main() {}\n", "zero width")
error("address of a bit-field", "struct S { uint8_t a : 3; };\nvoid main() { struct S s; uint8_t* p = &s.a; }\n", "cannot take the address")
error("a call in the lvalue", "struct S { uint8_t a : 3; };\nstruct S* f() { return 0; }\nvoid main() { f()->a = 1; }\n", "several times")
error("const bit-field target", "struct S { uint8_t a : 3; };\nvoid g(const struct S* s) { s->a = 1; }\nvoid main() {}\n", "read-only")
ok("bit-fields share a byte", "struct S { uint8_t a : 3; uint8_t b : 5; uint16_t c : 9; };\nuint8_t g;\nvoid main() { g = sizeof(struct S); }\n", has=(r"LD A, 3\b",))

# ---- --map
rc, msg, _ = compile("uint8_t g;\nvoid f() { g++; }\nvoid main() { f(); }\n", "--map", D + "/f.map")
txt = open(D + "/f.map").read() if rc == 0 else ""
for h in (r"== CODE", r"\bf\b", r"\bmain\b", r"== VARIABLES", r"\.bss \+0.*\s1\s+g", r"== TOTALS"):
    if not re.search(h, txt): bad += 1; print("FAIL --map: expected /%s/" % h)
# the VARIABLES table: header and rows share their columns (spaces only), also with a long address and a big size
rc, msg, _ = compile("uint8_t g = 1;\nuint16_t big[400];\nvoid main() { g++; big[1] = g; }\n", "--map", D + "/g.map", "--data-base", "0x8000")
txt = open(D + "/g.map").read() if rc == 0 else ""
sec = txt.split("== VARIABLES\n")[1].split("\n\n")[0].split("\n") if "== VARIABLES" in txt else []
if "\t" in txt or len(sec) < 3: bad += 1; print("FAIL --map: tab or table missing\n" + txt)
else:
    hdr = sec[0]; ends = hdr.index("size") + 4; starts = hdr.index("name")
    for row in sec[1:]:
        if not (len(row) > starts and row[ends - 1].isdigit() and row[ends] == " " and row[starts] != " " and row[starts - 1] == " "):
            bad += 1; print("FAIL --map: row not aligned with the header: %r / %r" % (hdr, row))

# ---- `T* const` makes the pointer read only, `const T*` makes what it points to read only
CP = "uint8_t a; uint8_t b;\n"
error("const pointer: assignment", CP + "void main() { uint8_t* const p = &a; p = &b; }\n", "read-only")
error("const pointer parameter: assignment", CP + "void f(uint8_t* const p) { p = &b; }\nvoid main() { f(&a); }\n", "read-only")
error("const pointer: ++", CP + "void main() { uint8_t* const p = &a; p++; }\n", "const")
error("const pointer: +=", CP + "void main() { uint8_t* const p = &a; p += 1; }\n", "read-only")
error("const pointer in a typedef", CP + "typedef uint8_t* P;\nvoid main() { const P p = &a; p = &b; }\n", "read-only")
error("const pointer element of an array", CP + "uint8_t* const t[2] = { &a, &b };\nvoid main() { t[0] = &b; }\n", "read-only")
error("pointer to a const pointer: *pp", CP + "void main() { uint8_t* const q = &a; uint8_t* const* pp = &q; *pp = &b; }\n", "read-only")
ok("const pointer: the pointee is writable", CP + "void main() { uint8_t* const p = &a; *p = 3; p[0] = 4; }\n")
ok("const pointer: copied into a plain pointer", CP + "void main() { uint8_t* const p = &a; uint8_t* q = p; q++; q = &b; }\n")
ok("pointer to const data moves", CP + "void main() { const uint8_t* p = &a; p++; p = &b; }\n")
error("pointer to const data: *p", CP + "void main() { const uint8_t* p = &a; *p = 1; }\n", "read-only")

print("features: %s" % ("%d problem(s)" % bad if bad else "ok"))
sys.exit(1 if bad else 0)
