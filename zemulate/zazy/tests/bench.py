#!/usr/bin/env python3
"""Cycle table of the math routines: compiles tests/bench_prog.zz, assembles it with the fixtures
(your Math.z80) and runs tools/z80bench on every routine (exhaustive / random inputs, results are
checked against a C reference).   usage: tests/bench.py [routine ...]"""
import os, shutil, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
asm = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
work = tempfile.mkdtemp(prefix="zazy-bench-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), work, dirs_exist_ok=True)
subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "-o", os.path.join(work, "b.z80"), os.path.join(ROOT, "tests", "bench_prog.zz")], check=True)
subprocess.run([asm, "b.z80", "b.bin", "b.sym"], cwd=work, check=True, capture_output=True)
r = subprocess.run([os.path.join(ROOT, "tools", "z80bench"), os.path.join(work, "b.bin"), os.path.join(work, "b.sym")] + sys.argv[1:])
shutil.rmtree(work, ignore_errors=True)
sys.exit(r.returncode)
