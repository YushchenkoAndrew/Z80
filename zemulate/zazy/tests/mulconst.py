#!/usr/bin/env python3
"""Exhaustive check of multiplication by constants: for every constant K the product x*K is computed
on the emulator for all 256 values of an 8 bit x and for a few hundred 16 bit x (edge values + random)
and compared with Python.   usage: tests/mulconst.py [--all]"""
import os, random, re, shutil, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
asm = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
random.seed(7)
consts = list(range(0, 130)) + [255, 256, 257, 300, 511, 512, 513, 640, 1000, 1023, 1024, 1025, 3000, 4095, 4097, 10000, 12345, 32767, 32768, 32769, 40000, 60000, 65280, 65281, 65534, 65535]
consts += [random.randrange(0, 65536) for _ in range(60)]
if "--all" in sys.argv: consts = list(range(0, 65536, 7)) + consts
xs16 = [0, 1, 2, 3, 5, 7, 8, 100, 255, 256, 257, 1000, 4660, 32767, 32768, 43690, 65534, 65535] + [random.randrange(0, 65536) for _ in range(46)]
BATCH = 12
work = tempfile.mkdtemp(prefix="zazy-mc-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)
bad = 0
for bi in range(0, len(consts), BATCH):
    ks = consts[bi:bi + BATCH]
    src = ["uint16_t xs[%d] = {%s};" % (len(xs16), ", ".join(map(str, xs16)))]
    for j in range(len(ks)):
        src.append("uint8_t o8_%d[256];" % j)
        src.append("uint16_t o16_%d[%d];" % (j, len(xs16)))
    src.append("void main() {")
    for j, k in enumerate(ks):
        src.append("  for (uint16_t i = 0; i < 256; i++) { uint8_t x = i; o8_%d[i] = x * %d; }" % (j, k & 255))
        src.append("  for (uint8_t i = 0; i < %d; i++) { uint16_t x = xs[i]; o16_%d[i] = x * %d; }" % (len(xs16), j, k))
    src.append("}")
    open(work + "/m.zz", "w").write("\n".join(src) + "\n")
    r = subprocess.run([ROOT + "/zazy", "--bare"] + os.environ.get("ZAZY_OPT", "").split() + ["-o", work + "/m.z80", work + "/m.zz"], capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
    text = open(work + "/m.z80").read()
    dbase = 0x8000
    # ZZ_BSS = ZZ_DATA + <size of the initialised data>
    m = re.search(r"ZZ_BSS EQU ZZ_DATA\+(\d+)", text); bss = dbase + int(m.group(1))
    def addr(name):
        m = re.search(r"^%s EQU (ZZ_DATA|ZZ_BSS)\+(\d+)" % name, text, re.M)
        return (dbase if m.group(1) == "ZZ_DATA" else bss) + int(m.group(2))
    subprocess.run([asm, "m.z80", "m.bin", "m.sym"], cwd=work, check=True, capture_output=True)
    dumps = []
    for j in range(len(ks)):
        dumps += ["--dump", "0x%x,256" % addr("_o8_%d" % j), "--dump", "0x%x,%d" % (addr("_o16_%d" % j), 2 * len(xs16))]
    r = subprocess.run([ROOT + "/tools/z80run", "-m", "400000000"] + dumps + [work + "/m.bin"], capture_output=True, text=True)
    lines = [l for l in r.stderr.splitlines() if l.startswith("@")]
    for j, k in enumerate(ks):
        b8 = bytes(int(v, 16) for v in lines[2 * j].split(":")[1].split())
        b16 = bytes(int(v, 16) for v in lines[2 * j + 1].split(":")[1].split())
        assert len(b8) == 256 and len(b16) == 2 * len(xs16), (len(b8), len(b16))
        assert any(b8) or k & 255 == 0, 'no data dumped'
        for x in range(256):
            if b8[x] != (x * k) & 255:
                bad += 1; print("8 bit  %d * %d: got %d want %d" % (x, k & 255, b8[x], (x * k) & 255)); break
        for i, x in enumerate(xs16):
            v = b16[2 * i] | (b16[2 * i + 1] << 8)
            if v != (x * k) & 0xFFFF:
                bad += 1; print("16 bit %d * %d: got %d want %d" % (x, k, v, (x * k) & 0xFFFF)); break
shutil.rmtree(work, ignore_errors=True)
print("%d constants checked, %d wrong" % (len(consts), bad))
sys.exit(1 if bad else 0)
