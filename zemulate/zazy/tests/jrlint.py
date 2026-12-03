#!/usr/bin/env python3
"""Lint for the silent JR / DJNZ truncation of the assembler.

  python3 tests/jrlint.py source.z80 image.bin image.sym

The k-th relative jump found in the binary (linear decode, the file must not contain data)
is paired with the k-th JR / DJNZ line of the source; the displacement the assembler produced
must be what the label asks for, and it has to fit in a signed byte.
"""
import re, sys

REL = {0x10, 0x18, 0x20, 0x28, 0x30, 0x38}
IMM8 = {0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E, 0x36, 0x3E, 0xC6, 0xCE, 0xD6, 0xDE, 0xE6, 0xEE, 0xF6, 0xFE, 0xD3, 0xDB} | REL
IMM16 = {0x01, 0x11, 0x21, 0x31, 0x22, 0x2A, 0x32, 0x3A, 0xC2, 0xC3, 0xC4, 0xCA, 0xCC, 0xCD, 0xD2, 0xD4, 0xDA, 0xDC, 0xE2, 0xE4, 0xEA, 0xEC, 0xF2, 0xF4, 0xFA, 0xFC}
IDX_D = {0x34, 0x35, 0x46, 0x4E, 0x56, 0x5E, 0x66, 0x6E, 0x7E, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x77,
         0x86, 0x8E, 0x96, 0x9E, 0xA6, 0xAE, 0xB6, 0xBE}

def length(b, i):
    op = b[i]
    if op == 0xCB: return 2
    if op == 0xED: return 4 if b[i + 1] in (0x43, 0x4B, 0x53, 0x5B, 0x63, 0x6B, 0x73, 0x7B) else 2
    if op in (0xDD, 0xFD):
        o2 = b[i + 1]
        if o2 == 0xCB: return 4
        if o2 in (0x21, 0x22, 0x2A, 0x36): return 4
        if o2 in IDX_D: return 3
        return 2
    if op in IMM16: return 3
    if op in IMM8: return 2
    return 1

def lint(src, binf, symf):
    syms = {}
    for l in open(symf):
        n, a = l.split(); syms[n] = int(a)
    targets = []
    for ln, line in enumerate(open(src), 1):
        code = line.split(";")[0]
        m = re.match(r"^\s*(JR|DJNZ)\s+(?:[A-Z]+\s*,\s*)?(@\w+)\s*-\s*\$", code, re.I)
        if m: targets.append((ln, m.group(2)))
        elif re.match(r"^\s*(JR|DJNZ)\b", code, re.I): targets.append((ln, None))
    b = open(binf, "rb").read()
    i = 0; k = 0; bad = 0
    while i < len(b):
        if b[i] in REL and k < len(targets):
            ln, lab = targets[k]; k += 1
            if lab is None or lab not in syms:
                print("%s:%d: relative jump without a label-$ operand" % (src, ln)); bad += 1
            else:
                d = syms[lab] - (i + 2)
                got = b[i + 1] - 256 if b[i + 1] > 127 else b[i + 1]
                if not -128 <= d <= 127:
                    print("%s:%d: %s is %d bytes away, JR/DJNZ reaches -128..127  (use JP)" % (src, ln, lab, d)); bad += 1
                elif d != got:
                    print("%s:%d: encoded displacement %d, expected %d" % (src, ln, got, d)); bad += 1
        i += length(b, i)
    if k != len(targets):
        print("%s: %d JR/DJNZ in the source but %d relative jumps in the binary (data inside?)" % (src, len(targets), k)); bad += 1
    return bad

if __name__ == "__main__":
    sys.exit(1 if lint(*sys.argv[1:4]) else 0)
