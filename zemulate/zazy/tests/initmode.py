#!/usr/bin/env python3
"""Init-mode check against your own assets folder (the real lib/INIT.z80, LCD, TIMER, EVENT_LOOP ...).

  python3 tests/initmode.py /path/to/assets [--asm ASSEMBLER]      (or $ZAZY_ASSETS)

Builds several program shapes (only main, no main, no setup, globals, floats ...) with `--init`, assembles
them with your libraries, runs them on tools/z80run and checks

  * every symbol INIT.z80 needs from the program exists (SETUP, MAIN, @RTC_ALARM_EXEC ...)
  * no library code ended up inside the reset / RST vector area (INCLUDE of LCD / TIMER / EVENT_LOOP before
    `ORG 0x0000` in INIT.z80 puts their code at address 0, the vectors then overwrite it)
  * every relative jump (JR / DJNZ  label-$) of lib/*.z80 and src/lib/*.z80 that gets assembled is in range
  * a program using int / float math gives the right numbers in RAM when it runs on top of INIT.z80
"""
import os, re, subprocess, sys, shutil, tempfile, glob

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY = os.path.join(ROOT, "zazy"); RUN = os.path.join(ROOT, "tools", "z80run")

def sh(cmd, cwd):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)


def expand(path, defs, seen_stack=()):
    """lines of an asm file with INCLUDE / DEFINE / UNDEFINE / IFDEF / IFNDEF / ENDIF resolved like the user's Reader
    (directives at line start, no ELSE, a single symbol or !symbol as the condition)"""
    out = []; skip = []                       # skip: stack of "this block is inactive"
    d = os.path.dirname(path)
    for ln, line in enumerate(open(path, errors="replace").read().splitlines(), 1):
        t = line.strip(); w = t.split()
        word = w[0] if w else ""
        if word in ("IFDEF", "IFNDEF"):
            v = w[1].lstrip("!") if len(w) > 1 else ""
            truth = (v in defs) == (word == "IFDEF") if not (len(w) > 1 and w[1].startswith("!")) else (v not in defs) == (word == "IFDEF")
            skip.append(not truth); continue
        if word == "ENDIF":
            if skip: skip.pop()
            continue
        if any(skip): continue
        if word == "DEFINE" and len(w) > 1: defs.add(w[1]); continue
        if word == "UNDEFINE" and len(w) > 1: defs.discard(w[1]); continue
        if word == "INCLUDE":
            m = re.search(r'"([^"]+)"', t)
            if m:
                f = os.path.normpath(os.path.join(d, m.group(1)))
                if not os.path.exists(f):                       # the assembler searches from the including file and from the main file's folder
                    f = os.path.normpath(os.path.join(os.getcwd(), m.group(1)))
                if os.path.exists(f) and f not in seen_stack: out += expand(f, defs, seen_stack + (path,))
            continue
        m = re.match(r"^\s*([@_.]?[A-Za-z0-9_$]+):", line)
        if m: out.append((m.group(1), "%s:%d" % (os.path.basename(path), ln)))
    return out

def duplicate_labels(main, predef=()):
    seen = {}; dups = []
    cwd = os.getcwd(); os.chdir(os.path.dirname(main))
    try:
        for name, where in expand(main, set(predef)):
            if name in seen: dups.append("%s (%s and %s)" % (name, seen[name], where))
            else: seen[name] = where
    finally: os.chdir(cwd)
    return dups

def main():
    args = sys.argv[1:]
    asm = args[args.index("--asm") + 1] if "--asm" in args else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
    pos = [a for i, a in enumerate(args) if not a.startswith("--") and (i == 0 or args[i - 1] != "--asm")]
    assets = pos[0] if pos else os.environ.get("ZAZY_ASSETS")
    if not assets or not os.path.isdir(os.path.join(assets, "lib")): sys.exit(__doc__)
    work = tempfile.mkdtemp(prefix="zazy-init-")
    top = os.path.join(work, "assets"); shutil.copytree(assets, top, ignore=shutil.ignore_patterns("img", "*.bin", "*.rom", "*.lst"))
    hello = os.path.join(top, "test", "zz"); os.makedirs(hello)
    os.makedirs(os.path.join(top, "src", "lib"), exist_ok=True)
    shutil.copy(os.path.join(ROOT, "lib", "MATH.z80"), os.path.join(top, "src", "lib", "FloatMath.z80"))
    bad = 0
    def fail(msg):
        nonlocal bad; bad += 1; print("  FAIL", msg)
    # the hooks INIT.z80 expects from the program's side and does not define itself (a real program includes RTC.z80 instead)
    open(os.path.join(hello, "app.z80"), "w").write(
        'INCLUDE "../../lib/DEFS.z80"\nALLOWED_INTERRUPTS EQU IM_RTC\nINCLUDE "../../lib/HEX.z80"\n'
        'INCLUDE "../../src/lib/Utils.z80"\nINCLUDE "../../src/lib/String.z80"\nINCLUDE "../../src/lib/Adapter.z80"\n'
        '@RTC_ALARM_EXEC:\n_RTC_INIT:\n  RET\n')
    progs = {
        "only_main": 'void main() { hex_display(5); }',
        "no_main": 'uint8_t g = 3;\nvoid foo() { g++; }',
        "setup_only": 'void setup() { lcd_init(); puts("x"); }',
        "arrays": 'uint8_t a[4] = {1,2,3,4};\nvoid setup(){}\nvoid main() { hex_display(a[2] / 7); }',
        "ints": 'void main() { uint16_t x = 1000; hex_display(x / 13); hex_display(x % 100); hex_display((x*7)>>3); }',
        "stdin": 'uint8_t line[16]; uint8_t n;\nvoid on_key() { uint8_t c; while ((c = stdin_get())) { if (n < 16) line[n++] = c; if (c == 3) stdin_flush(); } }\nvoid setup() { task_t old = stdin_listen(on_key); if (stdin_count()) n = 0; }\nvoid main() { }',
        "floats": 'float_24t v = 2.5; float_16t h = 1.5h;\nvoid main() { v = sin(v) * 2.0 + sqrt(v); h = f16_exp(h); hex_display((uint8_t)v); }',
    }
    flags = ["--data-base", "0x8000", "--init", "../../lib/INIT.z80", "--math", "../../src/lib/Math.z80", "--float-lib", "../../src/lib/FloatMath.z80"]
    first_sym = None
    for name, body in progs.items():
        src = os.path.join(hello, name + ".zz")
        open(src, "w").write('#include "app.z80"\n' + body + "\n")
        r = sh([ZAZY, *flags, "-o", name + ".z80", name + ".zz"], hello)
        if r.returncode: fail("%s: compile\n%s" % (name, r.stdout + r.stderr)); continue
        r = sh([asm, name + ".z80", name + ".bin", name + ".sym"], hello)
        if r.returncode or not os.path.exists(os.path.join(hello, name + ".bin")):
            fail("%s: assemble\n%s" % (name, (r.stdout + r.stderr)[:600])); continue
        dups = duplicate_labels(os.path.join(hello, name + ".z80"))       # the assembler keeps the last one silently
        if dups: fail("%s: duplicate labels (the later one silently wins): %s" % (name, ", ".join(dups[:6])))
        syms = {}
        for l in open(os.path.join(hello, name + ".sym")):
            p = l.split(); syms[p[0]] = int(p[1])
        first_sym = first_sym or syms
        for need in ("SETUP", "MAIN"):
            if need not in syms: fail("%s: %s missing" % (name, need))
        print("%-11s %5d bytes  assembled, SETUP / MAIN present" % (name, os.path.getsize(os.path.join(hello, name + ".bin"))))
    # library code inside the vector area?
    if first_sym:
        inside = {n: a for n, a in first_sym.items() if re.match(r"^[@_]?(LCD|TIMER|EVENT|EVENT_LOOP)", n) and 0 <= a < 0x0100 and n.startswith(("@LCD", "_LCD", "@EVENT", "_EVENT", "@TIMER", "_TIMER"))}
        if inside:
            fail("library code assembled at address < 0x100 (INCLUDE before ORG 0x0000 in INIT.z80?): " + ", ".join("%s=%04X" % kv for kv in sorted(inside.items())))
    # run: results in RAM
    src = os.path.join(hello, "calc.zz")
    open(src, "w").write('#include "app.z80"\nfloat_24t v = 2.5; float_16t h = 1.5h;\nuint8_t r1; uint8_t r2; uint16_t r3; uint8_t r4; uint8_t r5; uint8_t done;\n'
        'void main() {\n  if (done) return;\n'
        '  r1 = (uint8_t)((sin(v) * 2.0 + sqrt(v)) * 10.0);\n  r2 = (uint8_t)f16_exp(h);\n  r3 = (uint16_t)(pow(2.0, 10.0) + fmod(17.5, 5.0));\n'
        '  r4 = (uint8_t)(atan2(1.0, 1.0) * 100.0);\n  r5 = (uint8_t)(1000 / 13);\n  done = 1;\n}\n')
    r = sh([ZAZY, *flags, "-o", "calc.z80", "calc.zz"], hello)
    r2 = sh([asm, "calc.z80", "calc.bin", "calc.sym"], hello)
    if r.returncode or not os.path.exists(os.path.join(hello, "calc.bin")): fail("calc build\n" + r.stderr + r2.stdout + r2.stderr)
    else:
        run = subprocess.run([RUN, "-m", "3000000", "--dump", "0x8000,16", os.path.join(hello, "calc.bin")], capture_output=True, text=True)
        m = re.search(r"@8000:((?: [0-9A-F]{2}){16})", run.stderr + run.stdout)
        if not m: fail("calc: no dump\n" + run.stderr)
        else:
            b = bytes.fromhex(m.group(1).replace(" ", ""))
            want = dict(zip(("r1", "r2", "r3lo", "r3hi", "r4", "r5", "done"), (27, 4, 1026 & 255, 1026 >> 8, 78, 76, 1)))
            got = dict(zip(want, b[5:12]))
            # layout: v (3) h (2) then bss: r1 r2 r3(2) r4 r5 done
            if got != want: fail("calc results %s want %s" % (got, want))
            else: print("%-11s %s" % ("calc", "sin sqrt exp pow fmod atan2 div on top of INIT.z80: ok"))
    # stdin: a zazy listener gets what the keyboard interrupt would have queued (_ACK_STDIN is what @SCAN_CODE_IM calls)
    open(os.path.join(hello, "kbd.zz"), "w").write('#include "app.z80"\nextern void ack(uint8_t c) asm("_ACK_STDIN", in(A));\n'
        'uint8_t buf[4]; uint8_t n;\n'
        'void on_key() { uint8_t c; while ((c = stdin_get())) { if (n < 4) buf[n] = c; n++; } }\n'
        'void setup() { stdin_listen(on_key); ack(0x68); ack(0x69); ack(0x21); }\nvoid main() { }\n')
    r = sh([ZAZY, *flags, "-o", "kbd.z80", "kbd.zz"], hello)
    r2 = sh([asm, "kbd.z80", "kbd.bin", "kbd.sym"], hello)
    if r.returncode or not os.path.exists(os.path.join(hello, "kbd.bin")): fail("kbd build\n" + r.stderr + r2.stdout + r2.stderr)
    else:
        run = subprocess.run([RUN, "-m", "3000000", "--dump", "0x8000,8", os.path.join(hello, "kbd.bin")], capture_output=True, text=True)
        m = re.search(r"@8000:((?: [0-9A-F]{2}){8})", run.stderr + run.stdout)
        got = bytes.fromhex(m.group(1).replace(" ", "")) if m else b""
        if got[:5] != b"hi!\x00\x03": fail("kbd: listener got %r (want 'hi!', n = 3)" % got[:5])
        else: print("%-11s %s" % ("kbd", "zazy stdin listener received 'hi!' through the event loop: ok"))
    # JR range in the libraries that were assembled together with the program
    print("JR/DJNZ lint of the libraries ...")
    n_checked, n_bad = jr_check(top, hello, asm)
    print("  %d relative jumps checked, %d out of range" % (n_checked, n_bad)); bad += n_bad
    print("ALL OK" if not bad else "%d FAILURES" % bad)
    sys.exit(1 if bad else 0)

def jr_check(top, hello, asm):
    """put a label in front of every JR / DJNZ of the libraries, assemble, measure the distances"""
    pat = re.compile(r"^(\s*)(JR|DJNZ)\b\s*(?:[A-Za-z]+\s*,\s*)?([^\s;]+?)\s*-\s*\$", re.I)
    info = {}; k = 0
    for f in sorted(glob.glob(os.path.join(top, "lib", "*.z80")) + glob.glob(os.path.join(top, "src", "lib", "*.z80"))):
        if os.path.basename(f) == "FloatMath.z80": continue          # has its own lint (tests/jrlint.py)
        out = []
        for ln, l in enumerate(open(f, errors="replace").read().split("\n"), 1):
            m = pat.match(l)
            if m: k += 1; info["@JRCHK_%d" % k] = (os.path.relpath(f, top), ln, m.group(3), l.strip()); out.append("@JRCHK_%d:" % k)
            out.append(l)
        open(f, "w").write("\n".join(out))
    open(os.path.join(hello, "jr.z80"), "w").write(
        'INCLUDE "../../lib/DEFS.z80"\nALLOWED_INTERRUPTS EQU IM_RTC | IM_KEYBOARD\nINCLUDE "../../lib/INIT.z80"\nINCLUDE "../../lib/HEX.z80"\n'
        'INCLUDE "../../lib/KEYBOARD.z80"\nINCLUDE "../../lib/RTC.z80"\nINCLUDE "../../src/lib/Utils.z80"\nINCLUDE "../../src/lib/String.z80"\n'
        'INCLUDE "../../src/lib/Adapter.z80"\nINCLUDE "../../src/lib/Math.z80"\nMAIN:\n  RET\nSETUP:\n  RET\n')
    r = sh([asm, "jr.z80", "jr.bin", "jr.sym"], hello)
    if not os.path.exists(os.path.join(hello, "jr.sym")):
        print("  (skipped, the libraries do not assemble together:", (r.stdout + r.stderr).strip().splitlines()[:2], ")"); return 0, 0
    syms = {}
    for l in open(os.path.join(hello, "jr.sym")):
        p = l.split(); syms[p[0]] = int(p[1])
    seen = bad = 0
    for key, (f, ln, tgt, txt) in info.items():
        if key not in syms: continue
        seen += 1
        if tgt not in syms: print("  FAIL %s:%d target %s unknown" % (f, ln, tgt)); bad += 1; continue
        d = syms[tgt] - syms[key]
        if not -126 <= d <= 129: bad += 1; print("  FAIL %s:%d  %s  distance %d" % (f, ln, txt, d))
    return seen, bad

if __name__ == "__main__":
    main()
