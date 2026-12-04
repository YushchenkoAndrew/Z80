#!/usr/bin/env python3
"""Checks / and % on the emulator against Python:
  * constant divisors 1..255 (every 8 bit x) and many bigger ones (a few hundred 16 bit x),
  * variable divisors: all 65280 pairs of bytes, and 16 bit by 8 bit / 16 bit by 16 bit samples,
    compared through sums of quotients and remainders.
usage: tests/divconst.py"""
import os, random, re, shutil, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
asm = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
random.seed(11)
work = tempfile.mkdtemp(prefix="zazy-dc-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)

def build_run(src, dumps=()):
    open(work + "/d.zz", "w").write(src)
    r = subprocess.run([ROOT + "/zazy", "--bare"] + os.environ.get("ZAZY_OPT", "").split() + ["-o", work + "/d.z80", work + "/d.zz"], capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
    text = open(work + "/d.z80").read()
    bss = 0x8000 + int(re.search(r"ZZ_BSS EQU ZZ_DATA\+(\d+)", text).group(1))
    def addr(name):
        m = re.search(r"^%s EQU (ZZ_DATA|ZZ_BSS)\+(\d+)" % name, text, re.M)
        return (0x8000 if m.group(1) == "ZZ_DATA" else bss) + int(m.group(2))
    subprocess.run([asm, "d.z80", "d.bin", "d.sym"], cwd=work, check=True, capture_output=True)
    args = []
    for name, n in dumps: args += ["--dump", "0x%x,%d" % (addr(name), n)]
    r = subprocess.run([ROOT + "/tools/z80run", "-m", "2000000000"] + args + [work + "/d.bin"], capture_output=True, text=True)
    if "HALT" not in r.stderr: print("did not halt:", r.stderr[-300:]); sys.exit(1)
    return [bytes(int(v, 16) for v in l.split(":")[1].split()) for l in r.stderr.splitlines() if l.startswith("@")]

bad = 0
xs16 = [0, 1, 2, 9, 10, 11, 99, 100, 255, 256, 257, 999, 1000, 4660, 32767, 32768, 43690, 65534, 65535] + [random.randrange(0, 65536) for _ in range(45)]
consts = list(range(1, 256)) + [256, 257, 300, 511, 512, 513, 1000, 1023, 1024, 4660, 10000, 32767, 32768, 40000, 65535] + [random.randrange(1, 65536) for _ in range(30)]
BATCH = 8
for bi in range(0, len(consts), BATCH):
    ks = consts[bi:bi + BATCH]
    src = ["uint16_t xs[%d] = {%s};" % (len(xs16), ", ".join(map(str, xs16)))]
    for j in range(len(ks)):
        src += ["uint8_t d8_%d[256]; uint8_t m8_%d[256];" % (j, j), "uint16_t d16_%d[%d]; uint16_t m16_%d[%d];" % (j, len(xs16), j, len(xs16))]
    src.append("void main() {")
    for j, k in enumerate(ks):
        if k < 256:
            src.append("  for (uint16_t i = 0; i < 256; i++) { uint8_t x = i; d8_%d[i] = x / %d; m8_%d[i] = x %% %d; }" % (j, k, j, k))
        src.append("  for (uint8_t i = 0; i < %d; i++) { uint16_t x = xs[i]; d16_%d[i] = x / %d; m16_%d[i] = x %% %d; }" % (len(xs16), j, k, j, k))
    src.append("}")
    dumps = []
    for j in range(len(ks)): dumps += [("_d8_%d" % j, 256), ("_m8_%d" % j, 256), ("_d16_%d" % j, 2 * len(xs16)), ("_m16_%d" % j, 2 * len(xs16))]
    out = build_run("\n".join(src) + "\n", dumps)
    for j, k in enumerate(ks):
        d8, m8, d16, m16 = out[4 * j:4 * j + 4]
        if k < 256:
            for x in range(256):
                if d8[x] != x // k or m8[x] != x % k: bad += 1; print("8 bit %d / %d: got %d r %d" % (x, k, d8[x], m8[x])); break
        for i, x in enumerate(xs16):
            q = d16[2 * i] | d16[2 * i + 1] << 8; r = m16[2 * i] | m16[2 * i + 1] << 8
            if q != x // k or r != x % k: bad += 1; print("16 bit %d / %d: got %d r %d" % (x, k, q, r)); break
print("constant divisors: %d checked, %d wrong" % (len(consts), bad))

# variable divisors, through sums
pairs16 = [(random.randrange(0, 65536), random.randrange(1, 65536)) for _ in range(300)] + [(65535, 1), (65535, 65535), (0, 1), (255, 256), (256, 255), (32768, 128), (65535, 255), (65535, 256), (40000, 200)]
pairs168 = [(random.randrange(0, 65536), random.randrange(1, 256)) for _ in range(300)] + [(65535, 255), (65535, 128), (65535, 127), (40000, 200), (0, 1)]
src = ["uint16_t px[%d] = {%s};" % (len(pairs16), ", ".join(str(a) for a, b in pairs16)),
       "uint16_t py[%d] = {%s};" % (len(pairs16), ", ".join(str(b) for a, b in pairs16)),
       "uint16_t qx[%d] = {%s};" % (len(pairs168), ", ".join(str(a) for a, b in pairs168)),
       "uint8_t  qy[%d] = {%s};" % (len(pairs168), ", ".join(str(b) for a, b in pairs168)),
       "uint16_t res[8];",
       "void main() {",
       "  uint16_t s1 = 0, s2 = 0, s3 = 0, s4 = 0, s5 = 0, s6 = 0;",
       "  for (uint16_t i = 0; i < 256; i++) for (uint16_t j = 1; j < 256; j++) { uint8_t a = i; uint8_t b = j; s1 += a / b; s2 += a % b; }",
       "  for (uint16_t i = 0; i < %d; i++) { uint16_t a = px[i]; uint16_t b = py[i]; s3 += a / b; s4 += a %% b; }" % len(pairs16),
       "  for (uint16_t i = 0; i < %d; i++) { uint16_t a = qx[i]; uint8_t b = qy[i]; s5 += a / b; s6 += a %% b; }" % len(pairs168),
       "  res[0] = s1; res[1] = s2; res[2] = s3; res[3] = s4; res[4] = s5; res[5] = s6;", "}"]
out = build_run("\n".join(src) + "\n", [("_res", 16)])[0]
got = [out[2 * i] | out[2 * i + 1] << 8 for i in range(6)]
want = [sum(a // b for a in range(256) for b in range(1, 256)) & 0xFFFF, sum(a % b for a in range(256) for b in range(1, 256)) & 0xFFFF,
        sum(a // b for a, b in pairs16) & 0xFFFF, sum(a % b for a, b in pairs16) & 0xFFFF,
        sum(a // b for a, b in pairs168) & 0xFFFF, sum(a % b for a, b in pairs168) & 0xFFFF]
names = ["u8/u8 quotients", "u8%u8 remainders", "u16/u16 quotients", "u16%u16 remainders", "u16/u8 quotients", "u16%u8 remainders"]
for n, g, w in zip(names, got, want):
    if g != w: bad += 1; print("%s: got %d want %d" % (n, g, w))
print("variable divisors: sums %s" % ("match" if got == want else "DIFFER"))
shutil.rmtree(work, ignore_errors=True)
sys.exit(1 if bad else 0)
