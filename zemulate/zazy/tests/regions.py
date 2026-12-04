#!/usr/bin/env python3
"""Footprint and speed of tests/regions/demo.zz: every level as a whole, and the mixed build (-D MIXED: the file is -O1,
the hot functions carry `#pragma optimize O3 on`).  usage: tests/regions.py"""
import os, re, shutil, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
asm = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
work = tempfile.mkdtemp(prefix="zazy-regions-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)
src = os.path.join(ROOT, "tests", "regions", "demo.zz")
rows, ref = [], None
for name, flags in [("-O0", ["-O0"]), ("-O1", ["-O1"]), ("-O2", ["-O2"]), ("-O3", ["-O3"]), ("mixed: -O1 + hot at -O3", ["-O1", "-D", "MIXED"])]:
    tag = re.sub(r"\W", "_", name)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare"] + flags + ["-o", work + "/" + tag + ".z80", src], capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
    subprocess.run([asm, tag + ".z80", tag + ".bin", tag + ".sym"], cwd=work, check=True, capture_output=True)
    r = subprocess.run([os.path.join(ROOT, "tools", "z80run"), "-m", "500000000", work + "/" + tag + ".bin"], capture_output=True)
    t = int(re.search(r"t=(\d+)", r.stderr.decode()).group(1))
    out = r.stdout.decode("latin1")
    if ref is None: ref = out
    if out != ref: print("FAIL: %s prints %r, expected %r" % (name, out, ref)); sys.exit(1)
    rows.append((name, os.path.getsize(work + "/" + tag + ".bin"), t))
b0, t0 = rows[0][1], rows[0][2]
print("%-26s %8s %8s %12s %8s" % ("variant", "bytes", "vs O0", "T-states", "vs O0"))
for n, b, t in rows:
    print("%-26s %8d %+7.1f%% %12d %+7.1f%%" % (n, b, 100.0 * (b - b0) / b0, t, 100.0 * (t - t0) / t0))
print("output (identical everywhere): " + " ".join(ref.split()))
shutil.rmtree(work, ignore_errors=True)
