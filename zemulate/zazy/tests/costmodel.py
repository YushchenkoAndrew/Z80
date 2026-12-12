#!/usr/bin/env python3
"""The optimiser's instruction cost model (Opt::tstates, Opt::bytesOf) against the real thing, instruction by instruction.

  python3 tests/costmodel.py [-v]

Four numbers are kept apart on purpose (they are not interchangeable):
  size        bytes of one instruction: model (Opt::bytesOf) against what the assembler produced
  T once      T-states of one execution: model (Opt::tstates) against the emulator (tools/z80run) and against the Zilog manual
  weighted    loop weighted T (what the profitability checks compare): see tests/costloops.py
  measured    a whole program run on the emulator: see tests/costloops.py

The policy of the model is: a conditional jump / call / return counts as taken half of the time ((taken + not taken) / 2, rounded up),
an instruction that repeats with a register count (LDIR) counts one iteration. Everything else must be exact.
A line is OK (equal), POLICY (the half-taken rule), RUNTIME (depends on a register, one iteration is counted) or WRONG.
The emulator is checked against the manual too, so a wrong table in tools/z80run would show here as well."""
import os, re, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN = os.path.join(ROOT, "tools", "z80run")
DUMP = os.path.join(ROOT, "tools", "costdump")
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
VERBOSE = "-v" in sys.argv
D = tempfile.mkdtemp(prefix="zazy-cost-")

# (model op, model a, model b, assembler text, setup, Zilog T-states, kind)
#   kind: "" exact, "cond" conditional (Zilog = (taken, not taken)), "rep" repeats (Zilog = one iteration, last iteration)
#   branch targets are the label NEXT right behind the instruction
RAW = {}          # assembler text of the model -> the bytes to assemble instead (the assembler has no undocumented IXH / IXL / IYH / IYL, and no EX (SP),IX: the compiler writes bytes too)
def N(text, T, setup="", kind="", raw=None):
    if raw: RAW[text] = raw
    t = text.replace(",", " ,").split(None, 1)
    op = t[0]
    rest = [x.strip() for x in t[1].replace(" ,", ",").split(",", 1)] if len(t) > 1 else []
    a = rest[0] if rest else ""
    b = rest[1] if len(rest) > 1 else ""
    return ("N", op, a, b, text, setup, T, kind)

NZ_SET = "  XOR A\n"            # Z set, C clear
Z_SET = "  LD A, 1\n  OR A\n"      # Z clear, C clear
C_SET = "  SCF\n"
NC_SET = "  OR A\n"
def flags(cond, taken):
    """the setup that makes a jump on `cond` taken / not taken"""
    if cond == "": return ""
    return {("NZ", 1): Z_SET, ("NZ", 0): NZ_SET, ("Z", 1): NZ_SET, ("Z", 0): Z_SET, ("C", 1): C_SET, ("C", 0): NC_SET, ("NC", 1): NC_SET, ("NC", 0): C_SET}[(cond, taken)]

def J(op, cond, T, text=None):
    return ("J", op, cond, "NEXT", text or (op + " " + (cond + "," if cond else "") + "NEXT" + ("-$" if op != "JP" else "")), None, T, "cond" if cond or op == "DJNZ" else "")
CASES = []
add = CASES.append
# ---- 8 bit loads
for r in "BCDEHLA": add(N("LD A, %s" % r, 4))
add(N("LD B, 5", 7)); add(N("LD A, (HL)", 7)); add(N("LD (HL), D", 7)); add(N("LD (HL), 5", 10))
add(N("LD A, (DE)", 7)); add(N("LD (BC), A", 7)); add(N("LD A, (0x8100)", 13)); add(N("LD (0x8100), A", 13))
add(N("LD B, (IX+3)", 19)); add(N("LD (IX+3), E", 19)); add(N("LD (IX+3), 7", 19)); add(N("LD A, (IY+2)", 19))
add(N("LD A, IYL", 8, raw="DB 0xFD, 0x7D")); add(N("LD IYL, A", 8, raw="DB 0xFD, 0x6F")); add(N("LD IYL, 5", 11, raw="DB 0xFD, 0x2E, 5")); add(N("LD IYH, B", 8, raw="DB 0xFD, 0x60")); add(N("LD A, IXH", 8, raw="DB 0xDD, 0x7C"))
# ---- 16 bit loads
add(N("LD HL, 0x1234", 10)); add(N("LD BC, 0x1234", 10)); add(N("LD SP, 0x5000", 10)); add(N("LD IX, 0x1234", 14)); add(N("LD IY, 0x1234", 14))
add(N("LD HL, (0x8100)", 16)); add(N("LD (0x8100), HL", 16)); add(N("LD DE, (0x8100)", 20)); add(N("LD (0x8100), BC", 20)); add(N("LD (0x8100), DE", 20))
add(N("LD IX, (0x8100)", 20)); add(N("LD (0x8100), IY", 20)); add(N("LD SP, HL", 6)); add(N("LD SP, IX", 10))
add(N("PUSH BC", 11)); add(N("PUSH AF", 11)); add(N("PUSH IX", 15)); add(N("PUSH IY", 15))
add(N("POP BC", 10, "  PUSH BC\n")); add(N("POP AF", 10, "  PUSH BC\n")); add(N("POP IX", 14, "  PUSH BC\n")); add(N("POP IY", 14, "  PUSH BC\n"))
add(N("EX DE, HL", 4)); add(N("EX AF, AF'", 4)); add(N("EXX", 4)); add(N("EX (SP), HL", 19, "  PUSH BC\n")); add(N("EX (SP), IX", 23, "  PUSH BC\n", raw="DB 0xDD, 0xE3"))
# ---- 8 bit arithmetic / logic
for op in ("ADD A,", "ADC A,", "SUB", "SBC A,", "AND", "OR", "XOR", "CP"):
    add(N("%s B" % op, 4)); add(N("%s 5" % op, 7)); add(N("%s (HL)" % op, 7)); add(N("%s (IX+2)" % op, 19))
add(N("ADD A, IYL", 8, raw="DB 0xFD, 0x85")); add(N("CP IYH", 8, raw="DB 0xFD, 0xBC")); add(N("OR A", 4))
add(N("INC B", 4)); add(N("DEC B", 4)); add(N("INC (HL)", 11)); add(N("DEC (HL)", 11)); add(N("INC (IX+3)", 23)); add(N("DEC (IX+3)", 23)); add(N("INC IYL", 8, raw="DB 0xFD, 0x2C")); add(N("DEC IYH", 8, raw="DB 0xFD, 0x25"))
add(N("NEG", 8)); add(N("CPL", 4)); add(N("DAA", 4)); add(N("SCF", 4)); add(N("CCF", 4))
# ---- 16 bit arithmetic
for rr in ("BC", "DE", "HL", "SP"): add(N("ADD HL, %s" % rr, 11)); add(N("ADC HL, %s" % rr, 15)); add(N("SBC HL, %s" % rr, 15)); add(N("INC %s" % rr, 6)); add(N("DEC %s" % rr, 6))
add(N("ADD IX, SP", 15)); add(N("ADD IX, BC", 15)); add(N("ADD IY, DE", 15)); add(N("INC IX", 10)); add(N("DEC IY", 10))
# ---- rotates, shifts, bits
for op in ("RLCA", "RRCA", "RLA", "RRA"): add(N(op, 4))
for op in ("RLC", "RRC", "RL", "RR", "SLA", "SRA", "SRL"):
    add(N("%s B" % op, 8)); add(N("%s (HL)" % op, 15)); add(N("%s (IX+2)" % op, 23))
for op in ("BIT", "SET", "RES"):
    add(N("%s 3, B" % op, 8)); add(N("%s 3, (HL)" % op, 12 if op == "BIT" else 15)); add(N("%s 3, (IX+2)" % op, 20 if op == "BIT" else 23))
add(N("RLD", 18)); add(N("RRD", 18))
# ---- block instructions
add(N("LDIR", (21, 16), "  LD BC, 3\n", "rep")); add(N("LDDR", (21, 16), "  LD BC, 3\n", "rep")); add(N("LDI", 16)); add(N("CPIR", (21, 16), "  LD BC, 3\n", "rep"))
# ---- jumps, calls, returns
# (a branch is costed as the short JR form, the long JP form is chosen after the cost is taken: see tests/costmodel.md)
add(N("JP NEXT", 10)); add(N("JP NZ, NEXT", (10, 10), "", "cond")); add(N("JP (HL)", 4, "  LD HL, NEXT\n")); add(N("JP (IX)", 8, "  LD IX, NEXT\n"))
add(J("JR", "", 12)); add(J("JR", "NZ", (12, 7))); add(J("JR", "Z", (12, 7))); add(J("JR", "C", (12, 7))); add(J("JR", "NC", (12, 7)))
add(J("DJNZ", "", (13, 8), "DJNZ NEXT-$"))
add(N("CALL NEXT", 17)); add(N("CALL NZ, NEXT", (17, 10), "", "cond"))
add(N("RET", 10, "  LD HL, NEXT\n  PUSH HL\n"))
add(N("RET NZ", (11, 5), "  LD HL, NEXT\n  PUSH HL\n", "cond"))
add(N("RET Z", (11, 5), "  LD HL, NEXT\n  PUSH HL\n", "cond"))
add(N("RST 0x38", 11))
# ---- i/o and the rest
add(N("OUT (0x00), A", 11)); add(N("IN A, (0x00)", 11)); add(N("NOP", 4)); add(N("DI", 4)); add(N("EI", 4)); add(N("LD A, I", 9))

# tools -----------------------------------------------------------------------------------------------------
def run(prog, name):
    src = os.path.join(D, name + ".z80"); binp = os.path.join(D, name + ".bin")
    open(src, "w").write(prog)
    a = subprocess.run([ASM, src, binp, os.path.join(D, name + ".sym")], capture_output=True, text=True)
    if a.returncode: return None, None, (a.stdout + a.stderr).strip()[:160]
    r = subprocess.run([RUN, "-m", "100000", binp], capture_output=True, text=True)
    m = re.search(r"t=(\d+)", r.stdout + r.stderr)
    return int(m.group(1)), os.path.getsize(binp), ""

HEAD = "ORG 0\n  LD SP, 0x9000\n  LD HL, 0x8100\n  LD DE, 0x8200\n  LD BC, 1\n  LD IX, 0x8100\n  LD IY, 0x8100\n  LD A, 1\n"
def program(setup, ins, tail=""):
    return HEAD + setup + ins + "NEXT:\n  HALT\n" + tail

def condOf(c):
    """the condition of a conditional case: JR NZ,x / RET Z / CALL NZ,x / DJNZ"""
    kind, op, a, b, text, setup, T, k = c
    if kind == "J": return a if op != "DJNZ" else "DJNZ"
    m = re.match(r"(?:RET|CALL) (NZ|Z|C|NC)\b", text)
    return m.group(1) if m else ""

def measure(c, taken=1):
    """T-states and bytes of the instruction as run (taken = 1 / 0 picks the path of a conditional one)"""
    kind, op, a, b, text, setup, T, k = c
    ins = "  %s\n" % RAW.get(text, text)
    tail = "ORG 0x38\n  HALT\n" if text.startswith("RST") else ""
    if k == "cond":
        cc = condOf(c)
        setup = (setup or "") + ("  LD B, %d\n" % (2 if taken else 1) if cc == "DJNZ" else flags(cc, taken))
    setup = setup or ""
    t1, b1, e = run(program(setup, ins, tail), "i")
    if t1 is None: return None, None, e
    t0, b0, e = run(program(setup, "", tail), "b")
    return t1 - t0, b1 - b0, ""

def model(cases):
    lines = []
    for c in cases:
        kind, op, a, b = c[0], c[1], c[2], c[3]
        lines.append("%s|%s|%s|%s" % (kind, op, a, b))
    r = subprocess.run([DUMP], input="\n".join(lines) + "\n", capture_output=True, text=True)
    return [tuple(map(int, l.split())) for l in r.stdout.strip().split("\n")]

mod = model(CASES)
bad = 0
counts = {"OK": 0, "POLICY": 0, "RUNTIME": 0, "WRONG": 0}
rows = []
for c, (mT, mB) in zip(CASES, mod):
    kind, op, a, b, text, setup, T, k = c
    eT, eB, err = measure(c, 1)
    eT2 = measure(c, 0)[0] if k == "cond" else None
    if eT is None:
        rows.append((text, "ASM ERROR " + err)); bad += 1; counts["WRONG"] += 1; continue
    verdict = []
    # the emulator against the manual
    if k == "cond" or k == "rep":
        # run both paths: the emulator has to agree with the manual for the path measured here (taken / first); the other one is checked by the caller's setup variants
        pass
    ref_first = T[0] * 2 + T[1] if k == "rep" else T[0] if isinstance(T, tuple) else T          # (a block instruction run with BC = 3: two repeats and the last one)
    if eT != ref_first or (k == "cond" and eT2 != T[1]):
        verdict.append("EMULATOR %s != manual %s" % ((eT, eT2) if k == "cond" else eT, T))
        bad += 1
    # size
    if mB != eB and not text.startswith("RST"):                  # (the RST case moves a HALT to the vector: the size difference is not the instruction's)
        verdict.append("SIZE model %d != assembler %d" % (mB, eB))
        if not text.startswith("RST"): bad += 1; counts["WRONG"] += 1
    # T
    if k == "cond":
        want = (T[0] + T[1] + 1) // 2
        st = "OK" if mT == want else "WRONG"
        if st == "OK": counts["POLICY"] += 1
    elif k == "rep":
        st = "OK" if mT == T[0] else "WRONG"                       # the model counts one iteration (the register count is not known)
        if st == "OK": counts["RUNTIME"] += 1
    else:
        st = "OK" if mT == T else "WRONG"
        if st == "OK": counts["OK"] += 1
    if st == "WRONG":
        verdict.append("T model %d != %s (emulator %d)" % (mT, T, eT))
        bad += 1; counts["WRONG"] += 1
    rows.append((text, "; ".join(verdict) if verdict else "ok  model %d T %d B, emulator %d T %d B" % (mT, mB, eT, eB)))

for t, v in rows:
    if VERBOSE or not v.startswith("ok"): print("%-24s %s" % (t, v))
print("costmodel: %d instructions: %d exact, %d half-taken policy, %d runtime count, %d wrong" % (len(CASES), counts["OK"], counts["POLICY"], counts["RUNTIME"], counts["WRONG"]))
sys.exit(1 if bad else 0)
