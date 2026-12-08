#!/usr/bin/env python3
"""The globals are allocated from the heap: what the output looks like in each mode, and what happens when @MINIT was not called.
usage: tests/heap.py"""
import os, re, subprocess, sys, tempfile, shutil
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY, RUN = os.path.join(ROOT, "zazy"), os.path.join(ROOT, "tools", "z80run")
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
bad = 0
def fail(msg):
    global bad; bad += 1; print("FAIL " + msg)
d = tempfile.mkdtemp(prefix="zazy-heap-")
shutil.copytree(os.path.join(ROOT, "tests", "fixtures"), d, dirs_exist_ok=True)
SRC = "uint16_t g = 7;\nuint8_t buf[10];\nvoid main() { g++; buf[1] = 2; }\n"
open(d + "/p.zz", "w").write(SRC)
def compile(*flags):
    r = subprocess.run([ZAZY, *flags, "-o", d + "/p.z80", d + "/p.zz"], capture_output=True, text=True)
    return r, open(d + "/p.z80").read() if r.returncode == 0 else ""
# normal mode: the heap is the default
r, t = compile("--init", "INIT.z80")
if "ZZ_DATA EQU MEMORY_SRAM_ADDR+MEMORY_BLK_HDR" not in t or "CALL _MALLOC" not in t or "LD HL, 0x0C" not in t: fail("default mode does not allocate the globals:\n" + t[-900:])
# --data-base: the old fixed address, no heap
r, t = compile("--init", "INIT.z80", "--data-base", "0x9000")
if "ZZ_DATA EQU 0x9000" not in t or "_MALLOC" in t: fail("--data-base 0x9000 still uses the heap")
# --bare: the old fixed address unless --heap
r, t = compile("--bare")
if "ZZ_DATA EQU 0x8000" not in t or "_MALLOC" in t or "@MINIT" in t: fail("--bare changed")
r, t = compile("--bare", "--heap")
if "CALL @MINIT" not in t or "CALL _MALLOC" not in t: fail("--bare --heap: no @MINIT / _MALLOC")
r = subprocess.run([ZAZY, "--heap", "--data-base", "0x9000", "-o", d + "/x.z80", d + "/p.zz"], capture_output=True, text=True)
if r.returncode == 0 or "exclude each other" not in r.stderr: fail("--heap with --data-base is accepted")
# the failure path: without @MINIT the heap is empty memory, _MALLOC returns 0, @ZZ_INIT halts before main runs
prog = """#pragma define MINIT
#pragma define MALLOC
#pragma define FREE
#include "asm/intr.z80"
#include "asm/MALLOC.z80"
uint16_t g = 7;
void main() { putc('x'); }
"""
open(d + "/q.zz", "w").write(prog)
def runq(strip):
    r = subprocess.run([ZAZY, "--bare", "--heap", "--no-comments", "-o", d + "/q.z80", d + "/q.zz"], capture_output=True, text=True)
    if r.returncode: fail(r.stderr); return None
    t = open(d + "/q.z80").read()
    if strip: t = t.replace("  CALL @MINIT\n", "")
    open(d + "/q.z80", "w").write(t)
    r = subprocess.run([ASM, "q.z80", "q.bin"], cwd=d, capture_output=True, text=True)
    if r.returncode: fail(r.stdout + r.stderr); return None
    r = subprocess.run([RUN, "-m", "100000", d + "/q.bin"], capture_output=True)
    return r.stdout.decode("latin1"), r.returncode
got = runq(False)
if got != ("x", 0): fail("with @MINIT the program should print x, got %r" % (got,))
got = runq(True)
if got is not None and got != ("", 0): fail("without @MINIT the program must stop in @ZZ_INIT, got %r" % (got,))
print("heap: %d problem(s)" % bad)
shutil.rmtree(d, ignore_errors=True)
sys.exit(1 if bad else 0)
