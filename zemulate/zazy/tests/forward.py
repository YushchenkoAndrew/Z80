#!/usr/bin/env python3
"""Values are tracked across forward branches: a parameter that is stored in a frame slot, tested, and loaded again after a
branch is neither copied to another register nor stored at all when the register still holds it.
usage: tests/forward.py"""
import os, re, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = """void* malloc(uint16_t size) {
  if (size == 0) return (void*)0;
  return (void*)size;
}
uint16_t pick(uint16_t a) {
  if (a == 7) return 1;
  if (a > 100) return 100;
  return a;
}
void* lock_malloc(uint16_t size) {
  if (size == 0) return (void*)0;
  asm { CALL _INTR_LOCK }
  return (void*)0;
}
void main() { malloc(5); pick(3); lock_malloc(1); }
"""
bad = 0
d = tempfile.mkdtemp(prefix="zazy-fwd-")
open(d + "/f.zz", "w").write(SRC)
for lv in ("-O1", "-O2", "-O3"):
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", lv, "-o", d + "/f.z80", d + "/f.zz"], capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
    t = open(d + "/f.z80").read()
    m = re.search(r"^@malloc:\n(.*?)(?=\n\n|\Z)", t, re.M | re.S)
    body = [l.strip() for l in m.group(1).splitlines() if l.strip()]
    want = ["LD A, H", "OR L", "RET NZ", "LD HL, 0", "RET"]
    if body != want: bad += 1; print("FAIL %s malloc:\n  got  %s\n  want %s" % (lv, body, want))
    m = re.search(r"^@pick:\n(.*?)(?=\n\n|\Z)", t, re.M | re.S)
    if "(IX" in m.group(1): bad += 1; print("FAIL %s pick still uses a frame slot:\n%s" % (lv, m.group(1)))
    m = re.search(r"^@lock_malloc:\n(.*?)(?=\n\n|\Z)", t, re.M | re.S)       # an asm block of plain instructions is a black box
    body = [l.strip() for l in m.group(1).splitlines() if l.strip()]
    want = ["LD A, H", "OR L", "JR NZ, @lock_malloc__L0-$", "LD HL, 0", "RET", "@lock_malloc__L0:", "CALL _INTR_LOCK", "LD HL, 0", "RET"]
    if body != want: bad += 1; print("FAIL %s lock_malloc:\n  got  %s\n  want %s" % (lv, body, want))
print("forward: %d problem(s)" % bad)
sys.exit(1 if bad else 0)
