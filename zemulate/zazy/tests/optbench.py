#!/usr/bin/env python3
"""T-states and code size of small loops / call patterns at -O3, against a hand written version, for every optimisation round.

  python3 tests/optbench.py [--zazy PATH] [-O3] [--asm PATH]

Every case is compiled with --bare, assembled, and run on tools/z80run. The cost is the run of the program minus the run of the same
globals with an empty main (start up code), the size is the .bin minus that of the empty program. `--zazy` measures another
build (a copy of the tree before a change) the same way."""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN = os.path.join(ROOT, "tools", "z80run")
a = sys.argv[1:]
ZAZY = a[a.index("--zazy") + 1] if "--zazy" in a else os.path.join(ROOT, "zazy")
LEVEL = next((x for x in a if x in ("-O1", "-O2", "-O3")), "-O3")
ASM = a[a.index("--asm") + 1] if "--asm" in a else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
work = tempfile.mkdtemp(prefix="zazy-ob-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)


def measure(src):
    open(os.path.join(work, "p.zz"), "w").write(src)
    r = subprocess.run([ZAZY, "--bare", LEVEL, "-o", os.path.join(work, "p.z80"), os.path.join(work, "p.zz")], capture_output=True, text=True)
    if r.returncode: return None, None, r.stderr[:200]
    subprocess.run([ASM, "p.z80", "p.bin", "p.sym"], cwd=work, check=True, capture_output=True)
    o = subprocess.run([RUN, os.path.join(work, "p.bin")], capture_output=True, text=True)
    m = re.search(r"t=(\d+)", o.stdout + o.stderr)
    return int(m.group(1)), os.path.getsize(os.path.join(work, "p.bin")), ""


CASES = [
    ("for(i<64) buf[i]=v", "uint8_t buf[64];\n",
     "void fill(uint8_t v) { for (uint8_t i = 0; i < 64; i++) buf[i] = v; } void main() { fill(3); }",
     "void main(){ asm { LD A, 3\n LD HL, _buf\n LD B, 64\nL1: LD (HL), A\n INC HL\n DJNZ L1-$ } }"),
    ("pts[i].x += 1; pts[i].y += pts[i].x  x8", "struct P { uint8_t x; uint8_t y; uint16_t w; };\nstruct P pts[8];\n",
     "void mv() { for (uint8_t i = 0; i < 8; i++) { pts[i].x += 1; pts[i].y += pts[i].x; } } void main() { mv(); }",
     "void main(){ asm { LD HL, _pts\n LD B, 8\nL1: INC (HL)\n LD A, (HL)\n INC HL\n ADD A, (HL)\n LD (HL), A\n INC HL\n INC HL\n INC HL\n DJNZ L1-$ } }"),
    ("16 byte d[i]=s[i] copy", "uint8_t a[16]; uint8_t b[16];\n",
     "void cp(uint8_t* d, uint8_t* s) { for (uint8_t i = 0; i < 16; i++) d[i] = s[i]; } void main() { cp(a, b); }",
     "void main(){ asm { LD HL, _b\n LD DE, _a\n LD BC, 16\n LDIR } }"),
    ("uint16_t i<1000; big += i", "uint16_t big;\n",
     "void sm() { for (uint16_t i = 0; i < 1000; i++) big += i; } void main() { sm(); }",
     "void main(){ asm { LD BC, 0\n LD HL, (_big)\nL1: ADD HL, BC\n INC BC\n LD A, C\n SUB 0xE8\n LD A, B\n SBC A, 3\n JR C, L1-$\n LD (_big), HL } }"),
    ("while(n){x^=1;n--;} n=200", "uint8_t x;\n",
     "void w(uint8_t n) { while (n) { x ^= 1; n--; } } void main() { w(200); }",
     "void main(){ asm { LD B, 200\n LD HL, _x\nL1: LD A, (HL)\n XOR 1\n LD (HL), A\n DJNZ L1-$ } }"),
    ("for(i<10) put(i)", "uint8_t out[16]; uint8_t pos;\n#pragma used\nvoid put(uint8_t c) { out[pos] = c; pos++; }\n",
     "void f() { for (uint8_t i = 0; i < 10; i++) put(i); } void main() { f(); }",
     "void main(){ asm { LD C, 0\nL1: LD A, C\n CALL @put\n INC C\n LD A, C\n CP 10\n JR C, L1-$ } }"),
]

print("%-44s %9s %9s %9s   %6s %6s   (%s, %s)" % ("case", "compiler", "hand", "ratio", "bytes", "hand", LEVEL, os.path.basename(os.path.dirname(ZAZY)) or ZAZY))
for name, g, z, h in CASES:
    t0, s0, e = measure(g + "void main() {}")
    if t0 is None: print("ERR", e); continue
    tz, sz, e1 = measure(g + z)
    th, sh, e2 = measure(g + h)
    if tz is None or th is None: print("%-44s ERR %s %s" % (name, e1, e2)); continue
    print("%-44s %9d %9d %8.1fx   %6d %6d" % (name, tz - t0, th - t0, (tz - t0) / (th - t0), sz - s0, sh - s0))
shutil.rmtree(work, ignore_errors=True)
