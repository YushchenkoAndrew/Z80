#!/usr/bin/env python3
"""The loop weights of the cost model (Opt::weighted), on hand built code, so each claim about it is a test.

  python3 tests/costweight.py

How the weight is made: a loop is a label that a later branch jumps back to; every instruction from the label to the last jump back to it
counts x8, inside two loops x64, deeper no more. What that gets right, and what it knows it gets wrong:
  right   several jumps back to one label (a `continue`, a loop closed in two places) are ONE loop, not nested ones;
          a branch forward (an early exit, a `break`) adds no weight;
          loops one after the other each get x8; overlapping loops that are not nested each get their own range.
  wrong   (by design, documented in README) the x8 is not a trip count: a loop that runs twice or 250 times counts 8;
          the third level of nesting counts as the second (x64, the real ratio would be x512);
          the body of a called function is not part of the loop around the call (a CALL costs 17);
          a loop made by recursion, or by a jump table, is not seen;
          a repeating instruction (LDIR) counts one iteration.
The last four are asserted too, so a change of the model has to change this file knowingly."""
import os, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DUMP = os.path.join(ROOT, "tools", "costdump")
bad = 0

LD = "N|LD|A|B"          # 4 T, 1 byte
JNZ = lambda l: "J|JR|NZ|" + l      # 10 T, 2 bytes
JZ = lambda l: "J|JR|Z|" + l
JMP = lambda l: "J|JR||" + l        # 12 T
def L(n): return "L|" + n

def weights(blocks):
    text = ""
    for b in blocks: text += "\n".join(b) + "\nW\n"
    r = subprocess.run([DUMP], input=text, capture_output=True, text=True)
    out = []
    for l in r.stdout.split("\n"):
        if l.startswith("W "): out.append(tuple(map(int, l.split()[1:])))
    return out

def check(name, block, weighted, once=None, nbytes=None):
    global bad
    w, o, b = weights([block])[0]
    if w != weighted or (once is not None and o != once) or (nbytes is not None and b != nbytes):
        bad += 1
        print("FAIL %s: weighted %d (want %d), once %d (want %s), bytes %d (want %s)" % (name, w, weighted, o, once, b, nbytes))

# one loop: (4 + 10) x 8
check("one loop", [L("L1"), LD, JNZ("L1")], 14 * 8, 14, 3)
# straight code: x1
check("no loop", [LD, LD, LD], 12, 12, 3)
# a forward branch is not a loop
check("forward branch", [LD, JZ("X"), LD, L("X"), LD], 4 + 10 + 4 + 4, 22)
# two jumps back to one label: one loop, x8 (not x64)
check("two back edges, one head", [L("L1"), LD, JZ("L1"), LD, JNZ("L1")], (4 + 10 + 4 + 10) * 8, 28)
# early exit out of a loop: the exit branch is inside the loop (x8), the code behind it is not
check("early exit", [L("L1"), LD, JZ("X"), LD, JNZ("L1"), L("X"), LD], (4 + 10 + 4 + 10) * 8 + 4, 32)
# nested: inner x64, the rest of the outer x8
check("nested", [L("O"), LD, L("I"), LD, JNZ("I"), LD, JNZ("O")], 4 * 8 + 4 * 64 + 10 * 64 + 4 * 8 + 10 * 8, 32)
# three levels: the innermost is x64, not x512 (the cap is two levels)
check("three levels (capped)", [L("A"), L("B"), L("C"), LD, JNZ("C"), JNZ("B"), JNZ("A")], 4 * 64 + 10 * 64 + 10 * 64 + 10 * 8, None)
# two loops one after the other
check("sequential loops", [L("A"), LD, JNZ("A"), L("B"), LD, JNZ("B")], 14 * 8 * 2, 28)
# loops that overlap without nesting: the shared part counts twice
check("overlapping loops", [L("A"), LD, L("B"), LD, JNZ("A"), LD, JNZ("B")], 4 * 8 + 4 * 64 + 10 * 64 + 4 * 8 + 10 * 8, 32)
# a repeating instruction is one iteration, a call is 17 T whatever it does
check("LDIR in a loop", [L("A"), "N|LDIR||", JNZ("A")], (21 + 10) * 8, 31)
check("call in a loop", [L("A"), "N|CALL|f|", JNZ("A")], (17 + 10) * 8, 27)
# DJNZ closes a loop like any other branch
check("djnz", [L("A"), LD, "J|DJNZ||A"], (4 + 11) * 8, 15)
# a jump back that is not to a label of the block is not a loop here
check("jump to a label outside", [LD, JNZ("OUT")], 14, 14)
print("costweight: ok" if not bad else "costweight: %d problem(s)" % bad)
sys.exit(1 if bad else 0)
