#!/usr/bin/env python3
"""Source that is wrong or extreme must give an error (exit code 1), never a crash, a hang or an internal compiler error.
usage: tests/robust.py"""
import os, subprocess, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = tempfile.mkdtemp(prefix="zazy-robust-")
bad = 0

def run(src):
    open(D + "/r.zz", "w").write(src)
    r = subprocess.run([os.path.join(ROOT, "zazy"), "--bare", "-o", D + "/r.z80", D + "/r.zz"], capture_output=True, text=True, timeout=60)
    return r.returncode, r.stdout + r.stderr

def check(name, src, rc, text=""):
    global bad
    got, msg = run(src)
    if got != rc or text not in msg or "nternal" in msg:
        bad += 1; print("FAIL %s: wanted rc=%d with '%s', got rc=%d %s" % (name, rc, text, got, msg.strip()[:200]))

check("function defined twice", "void f() {}\nvoid f() {}\nvoid main() {}\n", 1, "redefinition of 'f'")
check("main defined three times", "void main() {}\nvoid main() {}\nvoid main() {}\n", 1, "redefinition of 'main'")
check("variable defined twice", "uint8_t a = 1;\nuint8_t a = 2;\nvoid main() {}\n", 1, "redefinition of 'a'")
check("200000 parentheses", "void main() { uint8_t a = " + "(" * 200000 + "1" + ")" * 200000 + "; }\n", 1, "nested too deeply")
check("100000 unary minus", "void main() { uint8_t a = " + "-" * 100000 + "1; }\n", 1, "nested too deeply")
check("100000 blocks", "void main() { " + "{" * 100000 + "}" * 100000 + " }\n", 1, "nested too deeply")
check("a long else-if ladder is fine", "uint8_t x; void main() { " + "if (x == 1) x = 2; else " * 150 + " x = 3; }\n", 0)
check("array as a statement", "void main() { uint8_t buf[4]; (buf); buf; }\n", 0)
check("struct as a statement", "struct S { uint8_t a; }; struct S s; struct S t[2]; uint8_t f() { return 1; }\nvoid main() { s; t[f()]; }\n", 0)
check("INT_MIN / -1 in a constant", "uint16_t x = (-2147483647 - 1) / -1;\nvoid main() {}\n", 1, "does not fit")
check("division by zero in asm braces", "void main() { asm { LD HL, {1/0} } }\n", 1, "division by zero")
print("robust: %s" % ("FAIL" if bad else "ok"))
raise SystemExit(1 if bad else 0)
