#!/usr/bin/env python3
"""#pragma optimize scoping: `optimize On` is for the next function with a body only, `optimize On on` ... `optimize On off` for everything in between,
`default` = the command line level (the older `optimize N` / `push N` / `pop` spelling is tested too).  A function body that gets a frame at -O0 has none at -O1 and up, that tells the level.
usage: tests/pragma.py"""
import os, re, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FN = "uint8_t %s(uint8_t a) { uint8_t t = a; return t + 1; }\n"        # a frame at -O0, none otherwise
SRC = ("uint8_t proto(uint8_t a);\n"                                    # a prototype does not use up the pragma below
       "#pragma optimize O%(first)s\n" + FN % "one" + FN % "after_one" +
       "#pragma optimize O%(first)s on\n" + FN % "r1" + FN % "r2" +
       "#pragma optimize O%(second)s\n" + FN % "r3" + FN % "r4" +
       "#pragma optimize O%(first)s off\n" + FN % "after_pop" +
       "#pragma optimize O%(first)s\n" + "uint8_t proto(uint8_t a) { uint8_t t = a; return t + 1; }\n"
       "#pragma optimize default\n" + FN % "dflt" + "void main() { one(1); after_one(1); r1(1); r2(1); r3(1); r4(1); after_pop(1); proto(1); dflt(1); }\n")

def newsyn(t):                      # the same pragmas in the older `optimize N` / `push N` / `pop` spelling
    st = []
    def push(m): st.append(m.group(1)); return "#pragma optimize push %s" % m.group(1)[1:]
    t = re.sub(r"#pragma optimize (O\d|default) on", push, t)
    t = re.sub(r"#pragma optimize (O\d|default) off", "#pragma optimize pop", t)
    return re.sub(r"#pragma optimize O(\d)\b(?! o)", r"#pragma optimize \1", t)
STYLES = (("new", lambda t: t), ("old", newsyn))

def frames(level, first, second, conv=lambda t: t):
    d = tempfile.mkdtemp(prefix="zazy-pragma-")
    open(d + "/p.zz", "w").write(conv(SRC % {"first": first, "second": second}))
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", level, "-o", d + "/p.z80", d + "/p.zz"], capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
    t = open(d + "/p.z80").read()
    res = {}
    for n in ("one", "after_one", "r1", "r2", "r3", "r4", "after_pop", "proto", "dflt"):
        m = re.search(r"^@%s:\n(.*?)(?=^@\w+:\n|^MAIN:)" % n, t, re.M | re.S)
        res[n] = "PUSH IX" in m.group(1) if m else None
    return res

bad = 0
for name, conv in STYLES:
    # command line -O3 (no frames), pragmas ask for -O0 (frames): which functions got the frame
    got = frames("-O3", "0", "3", conv)
    want = {"one": True, "after_one": False, "r1": True, "r2": True, "r3": False, "r4": True, "after_pop": False, "proto": True, "dflt": False}
    if got != want: bad += 1; print("FAIL [%s] -O3 with -O0 pragmas:\n  got  %s\n  want %s" % (name, got, want))
    # command line -O0 (frames everywhere), pragmas ask for -O1 / -O3 (no frames)
    got = frames("-O0", "1", "0", conv)
    want = {"one": False, "after_one": True, "r1": False, "r2": False, "r3": True, "r4": False, "after_pop": True, "proto": False, "dflt": True}
    if got != want: bad += 1; print("FAIL [%s] -O0 with -O1 pragmas:\n  got  %s\n  want %s" % (name, got, want))
    # a pragma in front of a statement: that statement only (loop inversion is an -O3 rewrite, it shows as a label `...b`)
    LOOPS = """uint8_t f(uint8_t n) {
      uint8_t i = 0, s = 0;
      while (i < n) { s += i; i++; }
      #pragma optimize O%s
      while (i > 0) { s += i; i--; }
      while (s > 200) { s -= 7; }
      return s;
    }
    void main() { f(3); }
    """
    for cmd, pr, want in (("-O1", "3", 1), ("-O3", "1", 2), ("-O3", "3", 3), ("-O1", "2", 0)):
        d = tempfile.mkdtemp(prefix="zazy-pragma-")
        open(d + "/l.zz", "w").write(conv(LOOPS % pr))
        r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "--no-comments", cmd, "-o", d + "/l.z80", d + "/l.zz"], capture_output=True, text=True)
        if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
        inverted = len(re.findall(r"^@f__L\d+b:", open(d + "/l.z80").read(), re.M))
        if inverted != want: bad += 1; print("FAIL [%s] %s with optimize %s before the 2nd loop: %d loops inverted, want %d" % (name, cmd, pr, inverted, want))
# diagnostics
for src, want in (("#pragma optimize O2 off\nvoid main() {}\n", "without a matching `on`"),
                  ("#pragma optimize O2 on\n#pragma optimize O1 off\nvoid main() {}\n", "does not match the open region"),
                  ("#pragma optimize O4\nvoid main() {}\n", "expects O0..O3"),
                  ("#pragma optimize O2 maybe\nvoid main() {}\n", "expects O0..O3")):
    d = tempfile.mkdtemp(prefix="zazy-pragma-")
    open(d + "/e.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "-o", d + "/e.z80", d + "/e.zz"], capture_output=True, text=True)
    if r.returncode == 0 or want not in r.stdout + r.stderr: bad += 1; print("FAIL diagnostic %r: %s" % (want, (r.stdout + r.stderr).strip()))
d = tempfile.mkdtemp(prefix="zazy-pragma-")
open(d + "/n.zz", "w").write("#pragma optimize O2 on\nuint8_t f(uint8_t a) { return a + 1; }\n#pragma optimize O2 off\nvoid main() { f(1); }\n")
if subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "-o", d + "/n.z80", d + "/n.zz"], capture_output=True).returncode: bad += 1; print("FAIL on / off region")
print("pragma: %d problem(s)" % bad)
sys.exit(1 if bad else 0)
