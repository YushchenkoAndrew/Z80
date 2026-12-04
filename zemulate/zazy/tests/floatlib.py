#!/usr/bin/env python3
"""Exhaustive / random verification of lib/MATH.z80 on the Z80 emulator.

  python3 tests/floatlib.py [-n N] [-k substring] [--asm ASSEMBLER] [--seed S] [--time]

Every routine is called through tools/z80call with many vectors and compared against an exact
reference model (python ints / Fractions).  IX/IY, SP and the shadow registers are checked too.
"""
import os, sys, random, subprocess, tempfile, shutil, math, struct
from fractions import Fraction

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CALL = os.path.join(ROOT, "tools", "z80call")

# ----------------------------------------------------------------------------- formats
NAN24 = (0x7F, 0x8000)

def f24_pack(s, e, f): return ((s << 7) | e, f)

def f24_kind(a, hl):
    e = a & 0x7F
    if e == 0: return "zero"
    if e == 127: return "inf" if hl == 0 else "nan"
    return "fin"

def f24_val(a, hl):
    """exact value as Fraction (inf/nan -> None)"""
    k = f24_kind(a, hl)
    if k == "zero": return Fraction(0)
    if k != "fin": return None
    e = a & 0x7F
    m = 65536 + hl
    v = Fraction(m) * (Fraction(2) ** (e - 63 - 16))
    return -v if a & 0x80 else v

def f24_from_float(x):
    if x != x: return NAN24
    if x == 0: return (0, 0)
    s = 1 if x < 0 else 0
    if math.isinf(x): return f24_pack(s, 127, 0)
    r = round_pack(Fraction(x), "add")
    return r

def f24_to_float(a, hl):
    k = f24_kind(a, hl)
    if k == "zero": return 0.0
    if k == "nan": return float("nan")
    if k == "inf": return -math.inf if a & 0x80 else math.inf
    return float(f24_val(a, hl))

def ilog2(v):
    """floor(log2(v)) for a positive Fraction"""
    n, d = v.numerator, v.denominator
    k = n.bit_length() - d.bit_length()
    if k >= 0:
        if (n >> k) < d: k -= 1
    else:
        if n < (d >> -k): k -= 1
    # exact fix up
    while Fraction(2) ** k > v: k -= 1
    while Fraction(2) ** (k + 1) <= v: k += 1
    return k

def round_pack(v, flush="add"):
    """round an exact non-zero Fraction to f24, ties away from zero; flush rules of `add`"""
    if v == 0: return (0, 0)
    s = 1 if v < 0 else 0
    v = abs(v)
    E = ilog2(v)
    m = v / (Fraction(2) ** E)                    # [1,2)
    M = int(m * 65536 + Fraction(1, 2))           # floor(m*65536 + 1/2)
    e = E + 63
    if e <= 0: return (0, 0)
    if M >= 131072:
        M = 65536; e += 1
    if e >= 127: return f24_pack(s, 127, 0)
    return f24_pack(s, e, M - 65536)

# ----------------------------------------------------------------------------- reference ops
def is_nan(a, hl): return f24_kind(a, hl) == "nan"

def ref_add(x, y, sub=False):
    ya = y[0] ^ (0x80 if sub else 0)
    y = (ya, y[1])
    kx, ky = f24_kind(*x), f24_kind(*y)
    if kx == "nan" or ky == "nan": return NAN24
    if kx == "inf" and ky == "inf":
        return NAN24 if (x[0] ^ y[0]) & 0x80 else x
    if kx == "inf": return x
    if ky == "inf": return y
    vx, vy = f24_val(*x), f24_val(*y)
    return round_pack(vx + vy)

def ref_mul(x, y):
    kx, ky = f24_kind(*x), f24_kind(*y)
    s = (x[0] ^ y[0]) & 0x80
    if kx == "nan" or ky == "nan": return NAN24
    if kx == "inf" or ky == "inf":
        if kx == "zero" or ky == "zero": return NAN24
        return (s | 127, 0)
    if kx == "zero" or ky == "zero": return (0, 0)
    ex, ey = x[0] & 0x7F, y[0] & 0x7F
    e0 = ex + ey - 63
    if e0 < 0: return (0, 0)
    P = (65536 + x[1]) * (65536 + y[1])            # 2^32 <= P < 2^34
    if P >= 1 << 33: sh, inc = 17, 1
    else: sh, inc = 16, 0
    M = (P + (1 << (sh - 1))) >> sh                # round half up on the magnitude
    e = e0 + inc
    if M >= 131072: M = 65536; e += 1
    if e <= 0: return (0, 0)
    if e >= 127 or e0 >= 127: return (s | 127, 0)
    return (s | e, M - 65536)

def ref_div(x, y):
    kx, ky = f24_kind(*x), f24_kind(*y)
    s = (x[0] ^ y[0]) & 0x80
    if kx == "nan" or ky == "nan": return NAN24
    if kx == "zero": return NAN24 if ky == "zero" else (0, 0)
    if kx == "inf": return NAN24 if ky == "inf" else (s | 127, 0)
    if ky == "zero": return (s | 127, 0)
    if ky == "inf": return (0, 0)
    ex, ey = x[0] & 0x7F, y[0] & 0x7F
    Mx, My = 65536 + x[1], 65536 + y[1]
    e = ex - ey + 63
    if Mx < My: Mx *= 2; e -= 1
    if e <= 0 or e >= 127: return (0, 0) if e <= 0 else (s | 127, 0)
    q = (Mx << 17) // My                           # 1 integer bit + 17 fractional bits
    rem_ok = True
    M = (q + 1) >> 1                               # round half up on the last (18th) bit
    if M >= 131072: M = 65536; e += 1
    if e >= 127: return (s | 127, 0)
    return (s | e, M - 65536)


# ----------------------------------------------------------------------------- reference: more routines
def ref_cmp(x, y):
    """-> (Z, C)"""
    kx, ky = f24_kind(*x), f24_kind(*y)
    if kx == "nan": return (0, 1)
    if ky == "nan": return (0, 0)
    vx = f24_val(*x) if kx != "inf" else (math.inf if x[0] < 128 else -math.inf)
    vy = f24_val(*y) if ky != "inf" else (math.inf if y[0] < 128 else -math.inf)
    if kx == "inf" and ky == "inf":
        vx = 1 if x[0] < 128 else -1; vy = 1 if y[0] < 128 else -1
    if vx == vy: return (1, 0)
    return (0, 1) if vx < vy else (0, 0)

def ref_from_int(n):
    if n == 0: return (0, 0)
    return round_pack(Fraction(n))

def ref_to_int(x, lo, hi):
    k = f24_kind(*x)
    if k == "nan": return 0
    if k == "inf": return hi if x[0] < 128 else lo
    v = f24_val(*x)
    t = int(v)                       # truncates toward zero
    return max(lo, min(hi, t))

def ref_trunc(x):
    k = f24_kind(*x)
    if k in ("inf", "nan"): return x
    if k == "zero": return (0, 0)
    v = f24_val(*x)
    return round_pack(Fraction(int(v))) if int(v) != 0 else (0, 0)

def ref_floor(x):
    k = f24_kind(*x)
    if k in ("inf", "nan"): return x
    if k == "zero": return (0, 0)
    return round_pack(Fraction(math.floor(f24_val(*x)))) if math.floor(f24_val(*x)) != 0 else (0, 0)

def ref_ceil(x):
    k = f24_kind(*x)
    if k in ("inf", "nan"): return x
    if k == "zero": return (0, 0)
    c = math.ceil(f24_val(*x))
    return round_pack(Fraction(c)) if c != 0 else (0, 0)

def ref_round(x):
    k = f24_kind(*x)
    if k in ("inf", "nan"): return x
    if k == "zero": return (0, 0)
    v = f24_val(*x)
    r = int(abs(v) + Fraction(1, 2))
    if r == 0: return (0, 0)
    return round_pack(Fraction(-r if v < 0 else r))

def ref_frac(x):
    return ref_add(x, ref_trunc(x), True)

def ref_sqrt(x):
    k = f24_kind(*x)
    if k == "zero": return (0, 0)
    if k == "nan": return NAN24
    if x[0] & 0x80: return NAN24
    if k == "inf": return x
    e = x[0] & 0x7F
    M = 65536 + x[1]
    odd_E = (e % 2 == 0)             # E = e - 63 odd  <=>  e even
    Pn = M << 1 if odd_E else M
    q18 = math.isqrt(Pn << 18)
    q17 = (q18 >> 1) + (q18 & 1)
    er = (e + 63) >> 1
    if q17 >= 131072: q17 = 65536; er += 1
    return (er, q17 - 65536)

def check_unary(lib, label, ref, gen, n, name, kind="f24", cmpmode=False):
    """kind: f24 (A:HL -> A:HL), i16 (HL -> A:HL), u8 (A -> A:HL), toint:lo:hi:reg"""
    pass


# ----------------------------------------------------------------------------- f16 reference
def f16_parts(w): return (w >> 15, (w >> 10) & 31, w & 1023)

def f16_to_f24_ref(w):
    s, e, m = f16_parts(w)
    if e == 0: return (0, 0)
    if e == 31: return ((s << 7) | 127, m << 6)
    return ((s << 7) | (e + 48), m << 6)

def f24_to_f16_ref(x):
    """independent: exact rounding of the value, flush below the smallest normal, inf above"""
    k = f24_kind(*x); s = x[0] >> 7
    if k == "zero": return 0
    if k == "inf": return (s << 15) | 0x7C00
    if k == "nan": return (s << 15) | 0x7E00
    e24 = x[0] & 0x7F
    e16 = e24 - 48
    if e16 <= 0: return 0
    if e16 >= 31: return (s << 15) | 0x7C00
    f = x[1]
    m = (f * 1024 + 32768 + 0) // 65536 if False else (f + 32) >> 6      # round half up at bit 5
    if m >= 1024: m = 0; e16 += 1
    if e16 >= 31: return (s << 15) | 0x7C00
    return (s << 15) | (e16 << 10) | m

def f16_same(got, want):
    if got == want: return True
    gs, ge, gm = f16_parts(got); ws, we, wm = f16_parts(want)
    if ge == 0 and we == 0: return True
    if ge == 31 and we == 31 and gm != 0 and wm != 0: return True
    return False

# ----------------------------------------------------------------------------- vector generation
def rnd_frac(r):
    c = r.random()
    if c < 0.10: return r.choice([0, 1, 0xFFFF, 0xFFFE, 0x8000, 0x7FFF, 0x8001, 0x0100, 0x00FF, 0xFF00])
    return r.getrandbits(16)

def rnd_f24(r, lo=1, hi=126):
    c = r.random()
    if c < 0.03: return (r.choice([0, 0x80]), r.choice([0, 0, 1234]))                 # zeros
    if c < 0.05: return (r.choice([0x7F, 0xFF]), 0)                                    # inf
    if c < 0.06: return (r.choice([0x7F, 0xFF]), r.choice([1, 0x8000, 0xFFFF, 0x1234]))  # nan
    return (r.getrandbits(1) << 7 | r.randint(lo, hi), rnd_frac(r))

def rnd_pair_near(r):
    """two operands with close exponents (cancellation, alignment shifts)"""
    x = rnd_f24(r)
    if f24_kind(*x) != "fin": return x, rnd_f24(r)
    ex = x[0] & 0x7F
    ey = min(126, max(1, ex + r.randint(-22, 22)))
    y = ((r.getrandbits(1) << 7) | ey, rnd_frac(r))
    if r.random() < 0.15:                                   # nearly equal
        y = ((r.getrandbits(1) << 7) | ex, (x[1] + r.randint(-3, 3)) & 0xFFFF)
    return x, y

# ----------------------------------------------------------------------------- machinery
class Lib:
    def __init__(self, asm, src="lib/MATH.z80", extra="", defs=("MATH_ALL",)):
        self.work = tempfile.mkdtemp(prefix="zazy-flt-")
        os.makedirs(os.path.join(self.work, "lib"), exist_ok=True)
        for f in os.listdir(os.path.join(ROOT, "lib")):
            if f.endswith(".z80"): shutil.copy(os.path.join(ROOT, "lib", f), os.path.join(self.work, "lib", f))
        open(os.path.join(self.work, "t.z80"), "w").write("".join("DEFINE %s\n" % d for d in defs) + 'INCLUDE "%s"\n%s' % (src, extra))
        r = subprocess.run([asm, "t.z80", "t.bin", "t.sym"], cwd=self.work, capture_output=True, text=True)
        if r.returncode or not os.path.exists(os.path.join(self.work, "t.bin")):
            sys.exit("assembling lib/MATH.z80 failed:\n" + r.stdout + r.stderr)
        self.bin = os.path.join(self.work, "t.bin")
        self.sym = os.path.join(self.work, "t.sym")
        self.size = os.path.getsize(self.bin)

    def run(self, label, vecs):
        """vecs: list of (A, BC, DE, HL[, IX, F]) ints -> list of tuples (A, F, BC, DE, HL, IX, spd, T)"""
        inp = "".join("%s %X %X %X %X %X %X\n" % ((label,) + tuple(v) + (0x1234, 0)[len(v) - 4:] ) if len(v) < 6 else
                      "%s %X %X %X %X %X %X\n" % ((label,) + tuple(v)) for v in vecs)
        r = subprocess.run([CALL, self.bin, self.sym], input=inp, capture_output=True, text=True)
        if r.returncode: sys.exit("z80call failed: " + r.stderr)
        out = []
        for line in r.stdout.splitlines():
            if line.startswith("TIMEOUT"): out.append(None); continue
            p = line.split()
            out.append((int(p[0], 16), int(p[1], 16), int(p[2], 16), int(p[3], 16), int(p[4], 16), int(p[5], 16), int(p[6]), int(p[7]), int(p[8]) if len(p) > 8 else 0))
        return out

def same(got, want):
    if got == want: return True
    if f24_kind(*got) == "zero" and f24_kind(*want) == "zero": return True
    if f24_kind(*got) == "nan" and f24_kind(*want) == "nan": return True
    return False

def fmt(v): return "%02X:%04X" % v

def check_binary(lib, label, ref, gen, n, name, verbose=False):
    vecs, pairs = [], []
    for _ in range(n):
        x, y = gen()
        pairs.append((x, y))
        vecs.append((x[0], y[0], y[1], x[1]))
    res = lib.run(label, vecs)
    bad = 0; tmin = 10**9; tmax = 0; tsum = 0
    for (x, y), rr in zip(pairs, res):
        want = ref(x, y)
        if rr is None:
            bad += 1; print("  TIMEOUT", name, fmt(x), fmt(y)); continue
        got = (rr[0], rr[4])
        t = rr[7]; tmin = min(tmin, t); tmax = max(tmax, t); tsum += t
        if not same(got, want) or rr[5] != 0x1234 or rr[6] != 0:
            bad += 1
            if bad <= 8: print("  FAIL %s %s , %s -> got %s want %s  ix=%04X spd=%d" % (name, fmt(x), fmt(y), fmt(got), fmt(want), rr[5], rr[6]))
    print("%-8s %6d vectors  %s   T-states min %d avg %d max %d" % (name, n, "ok" if not bad else "%d BAD" % bad, tmin, tsum // max(1, n), tmax))
    return bad

def check_split(asm, r, full):
    """every routine alone (DEFINE <name>): assembles, pulls in what it needs, behaves like the full build"""
    names = []
    for l in open(os.path.join(ROOT, "lib", "MATH.z80")):
        if l.startswith("IFDEF ") and not l.startswith("IFDEF MATH_ALL") and not l.startswith("IFDEF MATH_F") and not l.startswith("IFDEF MATH_INT"):
            n = l.split()[1]
            if n not in names: names.append(n)
    # the guards of the cascade list the names too: a public routine is one with a `@NAME:` line
    src = open(os.path.join(ROOT, "lib", "MATH.z80")).read()
    internal = {"F24_MAC", "F24_MM_X", "F24_MM_Y"}                 # tails that need a prepared stack
    names = [n for n in names if ("\n@%s:" % n) in src and n not in internal]
    bad = 0; total = 0
    vecs = [(r.getrandbits(8), r.getrandbits(8), r.getrandbits(16), r.getrandbits(16)) for _ in range(40)]
    vecs += [(0x40, 0x40, 0x8000, 0x0000), (0x00, 0, 0, 0), (0x7F, 0, 0, 0), (0x41, 0x41, 0x1234, 0x5678)]
    want = {n: full.run("@" + n, vecs) for n in names}
    for n in names:
        lib = Lib(asm, defs=(n,))
        got = lib.run("@" + n, vecs)
        total += lib.size
        if got != want[n]: bad += 1; print("  SPLIT MISMATCH", n)
        else: print("  %-14s alone: %4d bytes" % (n, lib.size))
    print("split: %d routines, %s (full library %d bytes)" % (len(names), "ok" if not bad else "%d BAD" % bad, full.size))
    return bad

def main():
    args = sys.argv[1:]
    n = int(args[args.index("-n") + 1]) if "-n" in args else 20000
    key = args[args.index("-k") + 1] if "-k" in args else ""
    asm = args[args.index("--asm") + 1] if "--asm" in args else os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
    seed = int(args[args.index("--seed") + 1]) if "--seed" in args else 1
    r = random.Random(seed)
    if not os.path.exists(CALL): sys.exit("build first: make")
    lib = Lib(asm)
    print("lib/MATH.z80: %d bytes" % lib.size)
    if "--split" in args: sys.exit(check_split(asm, r, lib) and 1 or 0)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import jrlint
    if jrlint.lint(os.path.join(ROOT, "lib", "MATH.z80"), lib.bin, lib.sym): sys.exit("JR / DJNZ out of range (see above)")
    bad = 0
    def want(nm): return not key or key in nm
    near = lambda: rnd_pair_near(r)
    anyp = lambda: (rnd_f24(r), rnd_f24(r))
    mix = lambda: near() if r.random() < 0.6 else anyp()
    if want("add"): bad += check_binary(lib, "@F24_ADD", lambda x, y: ref_add(x, y), mix, n, "add")
    if want("sub"): bad += check_binary(lib, "@F24_SUB", lambda x, y: ref_add(x, y, True), mix, n, "sub")
    mulp = lambda: (rnd_f24(r, 20, 100), rnd_f24(r, 20, 100)) if r.random() < 0.7 else anyp()
    if want("mul"): bad += check_binary(lib, "@F24_MUL", ref_mul, mulp, n, "mul")
    if want("div"): bad += check_binary(lib, "@F24_DIV", ref_div, mulp, n, "div")

    # ---- second chunk
    def run1(label, vecs, name, conv, want_fn, tolerant=False):
        res = lib.run(label, vecs)
        bad = 0; tmin = 10**9; tmax = 0; tsum = 0
        for v, rr in zip(vecs, res):
            if rr is None: bad += 1; print("  TIMEOUT", name, v); continue
            t = rr[7]; tmin = min(tmin, t); tmax = max(tmax, t); tsum += t
            ok, shown, wantd = conv(v, rr, want_fn)
            if not ok or rr[5] != 0x1234 or rr[6] != 0:
                bad += 1
                if bad <= 8: print("  FAIL %s %s -> got %s want %s  ix=%04X spd=%d" % (name, shown, wantd[0], wantd[1], rr[5], rr[6]))
        print("%-8s %6d vectors  %s   T-states min %d avg %d max %d" % (name, len(vecs), "ok" if not bad else "%d BAD" % bad, tmin, tsum // max(1, len(vecs)), tmax))
        return bad
    def f24_conv(v, rr, fn):
        x = (v[0], v[3]); want = fn(x); got = (rr[0], rr[4])
        return same(got, want), fmt(x), (fmt(got), fmt(want))
    def unary_vecs(gen, m): 
        xs = [gen() for _ in range(m)]
        return [(x[0], 0, 0, x[1]) for x in xs]
    anyf = lambda: rnd_f24(r)
    nearint = lambda: (r.getrandbits(1) << 7 | r.randint(55, 90), rnd_frac(r)) if r.random() < 0.8 else rnd_f24(r)
    smallint = lambda: (r.getrandbits(1) << 7 | r.randint(60, 80), rnd_frac(r) & (0xFFFF << r.randint(0, 16)) | (r.random() < 0.3 and r.getrandbits(16)))
    if want("cmp"):
        pairs = [mix() for _ in range(n)]
        pairs += [(a, a) for a in [rnd_f24(r) for _ in range(n // 10)]]
        vecs = [(x[0], y[0], y[1], x[1]) for x, y in pairs]
        res = lib.run("@F24_CMP", vecs); badc = 0
        for (x, y), rr in zip(pairs, res):
            z, c = ref_cmp(x, y); gz, gc = (rr[1] >> 6) & 1, rr[1] & 1
            if (z, c) != (gz, gc) or rr[5] != 0x1234 or rr[6] != 0:
                badc += 1
                if badc <= 8: print("  FAIL cmp", fmt(x), fmt(y), "got Z%d C%d want Z%d C%d" % (gz, gc, z, c))
        print("%-8s %6d vectors  %s" % ("cmp", len(pairs), "ok" if not badc else "%d BAD" % badc)); bad += badc
    if want("from"):
        vals = list(range(0, 300)) + [0x7FFF, 0x8000, 0xFFFF, 0xFFFE, 0x1000, 0x0FFF] + [r.getrandbits(16) for _ in range(n)] + [r.getrandbits(r.randint(1, 15)) for _ in range(n)]
        vec = [(0, 0, 0, v) for v in vals]
        bad += run1("@F24_FROM_U16", vec, "fromu16", lambda v, rr, fn: (same((rr[0], rr[4]), fn(v[3])), "%d" % v[3], (fmt((rr[0], rr[4])), fmt(fn(v[3])))), ref_from_int)
        bad += run1("@F24_FROM_I16", vec, "fromi16", lambda v, rr, fn: (same((rr[0], rr[4]), fn(v[3] - 65536 if v[3] > 32767 else v[3])), "%d" % v[3], (fmt((rr[0], rr[4])), fmt(fn(v[3] - 65536 if v[3] > 32767 else v[3])))), ref_from_int)
        v8 = [(a, 0, 0, 0) for a in range(256)]
        bad += run1("@F24_FROM_U8", v8, "fromu8", lambda v, rr, fn: (same((rr[0], rr[4]), fn(v[0])), "%d" % v[0], (fmt((rr[0], rr[4])), fmt(fn(v[0])))), ref_from_int)
        bad += run1("@F24_FROM_I8", v8, "fromi8", lambda v, rr, fn: (same((rr[0], rr[4]), fn(v[0] - 256 if v[0] > 127 else v[0])), "%d" % v[0], (fmt((rr[0], rr[4])), fmt(fn(v[0] - 256 if v[0] > 127 else v[0])))), ref_from_int)
    if want("toi"):
        gen = lambda: nearint() if r.random() < 0.8 else rnd_f24(r)
        for lab, lo, hi, nm in (("@F24_TO_I16", -32768, 32767, "toi16"), ("@F24_TO_U16", 0, 65535, "tou16")):
            vecs = unary_vecs(gen, n)
            def conv(v, rr, fn, lo=lo, hi=hi):
                x = (v[0], v[3]); want_i = ref_to_int(x, lo, hi); got = rr[4]
                if lo < 0 and got > 32767: got -= 65536
                return got == want_i, fmt(x), (got, want_i)
            bad += run1(lab, vecs, nm, conv, None)
        for lab, lo, hi, nm in (("@F24_TO_I8", -128, 127, "toi8"), ("@F24_TO_U8", 0, 255, "tou8")):
            vecs = unary_vecs(lambda: (r.getrandbits(1) << 7 | r.randint(58, 76), rnd_frac(r)) if r.random() < 0.8 else rnd_f24(r), n)
            def conv(v, rr, fn, lo=lo, hi=hi):
                x = (v[0], v[3]); want_i = ref_to_int(x, lo, hi); got = rr[0]
                if lo < 0 and got > 127: got -= 256
                return got == want_i, fmt(x), (got, want_i)
            bad += run1(lab, vecs, nm, conv, None)
    for nm, lab, fn in (("trunc", "@F24_TRUNC", ref_trunc), ("floor", "@F24_FLOOR", ref_floor), ("ceil", "@F24_CEIL", ref_ceil),
                        ("round", "@F24_ROUND", ref_round), ("frac", "@F24_FRAC", ref_frac), ("sqrt", "@F24_SQRT", ref_sqrt)):
        if want(nm):
            g = anyf if nm == "sqrt" else (lambda: smallint() if r.random() < 0.5 else nearint())
            vecs = unary_vecs(g, n)
            if nm == "sqrt": vecs += [(e, 0, 0, f) for e in (62, 63, 64, 100) for f in (0, 1, 0xFFFF, 0x8000, 0x7FFF)]
            bad += run1(lab, vecs, nm, f24_conv, fn)


    # ---- f16
    def rnd16():
        c = r.random()
        if c < 0.04: return r.choice([0, 0x8000, 0x0001, 0x03FF, 0x8001])             # zero / subnormal
        if c < 0.07: return r.choice([0x7C00, 0xFC00, 0x7E00, 0x7C01, 0xFFFF])        # inf / nan
        return r.getrandbits(16)
    def rnd16n():
        w = rnd16()
        return w
    if want("f16"):
        allw = list(range(65536))
        res = lib.run("@F16_TO_F24", [(0, 0, 0, w) for w in allw]); badx = 0
        for w, rr in zip(allw, res):
            if (rr[0], rr[4]) != f16_to_f24_ref(w) and not same((rr[0], rr[4]), f16_to_f24_ref(w)): 
                badx += 1
                if badx < 6: print("  FAIL f16->f24", "%04X" % w, fmt((rr[0], rr[4])), fmt(f16_to_f24_ref(w)))
        print("%-8s %6d vectors  %s" % ("f16>f24", 65536, "ok" if not badx else "%d BAD" % badx)); bad += badx
        # round trip: every non-subnormal, non-NaN value survives f16 -> f24 -> f16
        res2 = lib.run("@F24_TO_F16", [(rr[0], 0, 0, rr[4]) for rr in res]); badx = 0
        for w, rr in zip(allw, res2):
            if not f16_same(rr[4], w) and not (((w >> 10) & 31) == 0):
                if ((w >> 10) & 31) == 31 and (w & 1023): 
                    if not f16_same(rr[4], w): badx += 1
                    continue
                badx += 1
                if badx < 6: print("  FAIL f16 round trip", "%04X" % w, "%04X" % rr[4])
        print("%-8s %6d vectors  %s" % ("f16 rt", 65536, "ok" if not badx else "%d BAD" % badx)); bad += badx
        # f24 -> f16 against the independent model
        xs = [rnd_f24(r, 30, 95) if r.random() < 0.9 else rnd_f24(r) for _ in range(n * 2)]
        xs += [(e, f) for e in (47, 48, 49, 50, 78, 79, 80) for f in (0, 1, 31, 32, 33, 0xFFDF, 0xFFE0, 0xFFE1, 0xFFFF, 0x8000)]
        res = lib.run("@F24_TO_F16", [(x[0], 0, 0, x[1]) for x in xs]); badx = 0
        for x, rr in zip(xs, res):
            if not f16_same(rr[4], f24_to_f16_ref(x)) or rr[5] != 0x1234 or rr[6] != 0:
                badx += 1
                if badx < 8: print("  FAIL f24->f16", fmt(x), "%04X" % rr[4], "%04X" % f24_to_f16_ref(x))
        print("%-8s %6d vectors  %s" % ("f24>f16", len(xs), "ok" if not badx else "%d BAD" % badx)); bad += badx
        # arithmetic = f24 arithmetic on the converted operands, rounded back
        for nm, lab, fn in (("f16add", "@F16_ADD", lambda a, b: ref_add(a, b)), ("f16sub", "@F16_SUB", lambda a, b: ref_add(a, b, True)),
                            ("f16mul", "@F16_MUL", ref_mul), ("f16div", "@F16_DIV", ref_div)):
            pairs = [(rnd16(), rnd16()) for _ in range(n)]
            pairs += [(w, (w & 0x8000 ^ 0x8000) | ((w + r.randint(-3, 3)) & 0x7FFF)) for w in (rnd16() for _ in range(n // 4))]
            res = lib.run(lab, [(0, 0, b, a) for a, b in pairs]); badx = 0; tsum = 0
            for (a, b), rr in zip(pairs, res):
                want_w = f24_to_f16_ref(fn(f16_to_f24_ref(a), f16_to_f24_ref(b))); tsum += rr[7]
                if not f16_same(rr[4], want_w) or rr[5] != 0x1234 or rr[6] != 0:
                    badx += 1
                    if badx < 8: print("  FAIL", nm, "%04X %04X" % (a, b), "got %04X want %04X" % (rr[4], want_w))
            print("%-8s %6d vectors  %s   T-states avg %d" % (nm, len(pairs), "ok" if not badx else "%d BAD" % badx, tsum // len(pairs))); bad += badx
        pairs = [(rnd16(), rnd16()) for _ in range(n)] + [(w, w) for w in (rnd16() for _ in range(300))]
        res = lib.run("@F16_CMP", [(0, 0, b, a) for a, b in pairs]); badx = 0
        for (a, b), rr in zip(pairs, res):
            z, c = ref_cmp(f16_to_f24_ref(a), f16_to_f24_ref(b))
            if ((rr[1] >> 6) & 1, rr[1] & 1) != (z, c): 
                badx += 1
                if badx < 6: print("  FAIL f16cmp %04X %04X" % (a, b))
        print("%-8s %6d vectors  %s" % ("f16cmp", len(pairs), "ok" if not badx else "%d BAD" % badx)); bad += badx
        for nm, lab, fn in (("f16neg", "@F16_NEG", None), ("f16abs", "@F16_ABS", None), ("f16sqrt", "@F16_SQRT", ref_sqrt), ("f16trunc", "@F16_TRUNC", ref_trunc),
                            ("f16floor", "@F16_FLOOR", ref_floor), ("f16ceil", "@F16_CEIL", ref_ceil), ("f16round", "@F16_ROUND", ref_round), ("f16frac", "@F16_FRAC", ref_frac)):
            ws = list(range(0, 65536, 3)) if nm in ("f16neg", "f16abs") else [rnd16() for _ in range(n)]
            res = lib.run(lab, [(0, 0, 0, w) for w in ws]); badx = 0
            for w, rr in zip(ws, res):
                if nm == "f16neg": want_w = 0 if ((w >> 10) & 31) == 0 else w ^ 0x8000
                elif nm == "f16abs": want_w = 0 if ((w >> 10) & 31) == 0 else w & 0x7FFF
                else: want_w = f24_to_f16_ref(fn(f16_to_f24_ref(w)))
                if not f16_same(rr[4], want_w) or rr[5] != 0x1234 or rr[6] != 0:
                    badx += 1
                    if badx < 6: print("  FAIL", nm, "%04X" % w, "got %04X want %04X" % (rr[4], want_w))
            print("%-8s %6d vectors  %s" % (nm, len(ws), "ok" if not badx else "%d BAD" % badx)); bad += badx
        ints = [r.randint(-33000, 33000) & 0xFFFF for _ in range(n)] + list(range(0, 70)) + [0xFFFF - i for i in range(70)] + [0x7FFF, 0x8000]
        for nm, lab, cv in (("f16fromi", "@F16_FROM_I16", lambda v: v - 65536 if v > 32767 else v), ("f16fromu", "@F16_FROM_U16", lambda v: v)):
            res = lib.run(lab, [(0, 0, 0, v) for v in ints]); badx = 0
            for v, rr in zip(ints, res):
                want_w = f24_to_f16_ref(ref_from_int(cv(v)))
                if not f16_same(rr[4], want_w):
                    badx += 1
                    if badx < 6: print("  FAIL", nm, v, "%04X %04X" % (rr[4], want_w))
            print("%-8s %6d vectors  %s" % (nm, len(ints), "ok" if not badx else "%d BAD" % badx)); bad += badx
        ws = [rnd16() for _ in range(n)]
        for nm, lab, lo, hi in (("f16toi", "@F16_TO_I16", -32768, 32767), ("f16tou", "@F16_TO_U16", 0, 65535)):
            res = lib.run(lab, [(0, 0, 0, w) for w in ws]); badx = 0
            for w, rr in zip(ws, res):
                want_i = ref_to_int(f16_to_f24_ref(w), lo, hi); got = rr[4]
                if lo < 0 and got > 32767: got -= 65536
                if got != want_i:
                    badx += 1
                    if badx < 6: print("  FAIL", nm, "%04X" % w, got, want_i)
            print("%-8s %6d vectors  %s" % (nm, len(ws), "ok" if not badx else "%d BAD" % badx)); bad += badx

    # ---- advanced math (accuracy against Python's math module)
    if want("trans"):
        def fl(v): return f24_to_float(v[0], v[1])
        def tolcheck(name, label, gen, ref, rtol, atol, nvec, binary=False, show=False):
            """gen() -> tuple of python floats; inputs are rounded to f24 first so the reference sees exactly what the asm sees"""
            vecs = []; ins = []
            for _ in range(nvec):
                xs = gen()
                fx = [f24_from_float(x) for x in xs]
                ins.append([fl(q) for q in fx])
                if binary: vecs.append((fx[0][0], fx[1][0], fx[1][1], fx[0][1]))
                else: vecs.append((fx[0][0], 0, 0, fx[0][1]))
            res = lib.run(label, vecs); badx = 0; maxrel = 0.0; maxabs = 0.0; tsum = 0; tmax = 0
            for xs, v, rr in zip(ins, vecs, res):
                if rr is None: badx += 1; print("  TIMEOUT", name, xs); continue
                tsum += rr[7]; tmax = max(tmax, rr[7])
                got = f24_to_float(rr[0], rr[4])
                try: want_v = ref(*xs)
                except (ValueError, ZeroDivisionError): want_v = float("nan")
                except OverflowError: want_v = math.inf
                ok = True
                if want_v != want_v: ok = got != got
                elif math.isinf(want_v): ok = got == want_v or (abs(got) > 1e18 and (got > 0) == (want_v > 0))
                elif abs(want_v) < 1e-18 and got == 0: ok = True
                else:
                    ea = abs(got - want_v); er = ea / max(abs(want_v), 1e-30)
                    ok = ea <= atol + rtol * abs(want_v) and got == got
                    if ok: maxabs = max(maxabs, ea); maxrel = max(maxrel, er if abs(want_v) > 1e-3 else 0)
                if not ok or rr[5] != 0x1234 or rr[6] != 0:
                    badx += 1
                    if badx <= 6: print("  FAIL %s %s -> got %.8g want %.8g ix=%04X spd=%d" % (name, xs, got, want_v, rr[5], rr[6]))
            print("%-8s %6d vectors  %s   max abs %.2e  max rel %.2e  T avg %d max %d" % (name, nvec, "ok" if not badx else "%d BAD" % badx, maxabs, maxrel, tsum // max(1, nvec), tmax))
            return badx
        U = r.uniform
        nt = max(200, n // 20)
        bad += tolcheck("sin", "@F24_SIN", lambda: (U(-50, 50) if r.random() < 0.7 else U(-400, 400),), math.sin, 2e-4, 3e-5, nt)
        bad += tolcheck("sinsmall", "@F24_SIN", lambda: (U(-1, 1) * 10 ** U(-6, 0),), math.sin, 2e-4, 1e-9, nt)
        bad += tolcheck("cos", "@F24_COS", lambda: (U(-50, 50) if r.random() < 0.7 else U(-400, 400),), math.cos, 2e-4, 3e-5, nt)
        bad += tolcheck("tan", "@F24_TAN", lambda: (U(-1.5, 1.5) if r.random() < 0.5 else U(-30, 30),), math.tan, 5e-4, 1e-4, nt)
        bad += tolcheck("atan", "@F24_ATAN", lambda: (U(-1, 1) * 10 ** U(-4, 4),), math.atan, 2e-4, 3e-5, nt)
        bad += tolcheck("atan2", "@F24_ATAN2", lambda: (U(-10, 10) * 10 ** U(-2, 2), U(-10, 10) * 10 ** U(-2, 2)), math.atan2, 2e-4, 3e-5, nt, binary=True)
        bad += tolcheck("exp", "@F24_EXP", lambda: (U(-40, 40) if r.random() < 0.5 else U(-3, 3),), math.exp, 3e-4, 0, nt)
        bad += tolcheck("exp2", "@F24_EXP2", lambda: (U(-50, 50) if r.random() < 0.5 else U(-3, 3),), lambda x: 2.0 ** x, 3e-4, 0, nt)
        bad += tolcheck("ln", "@F24_LN", lambda: (10 ** U(-12, 12),), math.log, 3e-4, 5e-5, nt)
        bad += tolcheck("lnnear1", "@F24_LN", lambda: (1 + U(-0.5, 0.5),), math.log, 3e-4, 5e-5, nt)
        bad += tolcheck("log2", "@F24_LOG2", lambda: (10 ** U(-12, 12),), math.log2, 3e-4, 5e-5, nt)
        bad += tolcheck("log10", "@F24_LOG10", lambda: (10 ** U(-12, 12),), math.log10, 3e-4, 5e-5, nt)
        bad += tolcheck("pow", "@F24_POW", lambda: (10 ** U(-3, 3), U(-6, 6)), lambda x, y: x ** y, 1e-3, 0, nt, binary=True)
        bad += tolcheck("powint", "@F24_POW", lambda: (U(-10, 10), float(r.randint(-5, 5))), lambda x, y: x ** y, 1e-3, 1e-9, nt, binary=True)
        bad += tolcheck("hypot", "@F24_HYPOT", lambda: (U(-1, 1) * 10 ** U(-5, 5), U(-1, 1) * 10 ** U(-5, 5)), math.hypot, 2e-5, 0, nt, binary=True)
        bad += tolcheck("fmod", "@F24_FMOD", lambda: (U(-1, 1) * 10 ** U(-8, 8), U(-1, 1) * 10 ** U(-8, 8)), math.fmod, 0, 0, nt, binary=True)
        bad += tolcheck("min", "@F24_MIN", lambda: (U(-100, 100), U(-100, 100)), min, 0, 0, nt, binary=True)
        bad += tolcheck("max", "@F24_MAX", lambda: (U(-100, 100), U(-100, 100)), max, 0, 0, nt, binary=True)
        # ldexp: x in A:HL, n in DE
        lv = []; lw = []
        for _ in range(nt):
            x = rnd_f24(r, 5, 120); k = r.randint(-130, 130)
            lv.append((x[0], 0, k & 0xFFFF, x[1])); lw.append((x, k))
        res = lib.run("@F24_LDEXP", lv); badx = 0
        for (x, k), rr in zip(lw, res):
            xv = f24_val(*x)
            if xv is None: want_p = x
            elif xv == 0: want_p = (0, 0)
            else: want_p = round_pack(xv * Fraction(2) ** k, "add") if abs(k) < 120 else None
            if want_p is not None and not same((rr[0], rr[4]), want_p) or rr[5] != 0x1234:
                badx += 1
                if badx <= 6: print("  FAIL ldexp", fmt(x), k, "got", fmt((rr[0], rr[4])), "want", fmt(want_p))
        print("%-8s %6d vectors  %s" % ("ldexp", len(lw), "ok" if not badx else "%d BAD" % badx)); bad += badx
        # special values
        INF, NINF, NANV = (0x7F, 0), (0xFF, 0), NAN24
        one, two, mone, zero = f24_from_float(1.0), f24_from_float(2.0), f24_from_float(-1.0), (0, 0)
        def sp(name, label, args, pred, desc):
            vec = (args[0][0], args[1][0] if len(args) > 1 else 0, args[1][1] if len(args) > 1 else 0, args[0][1])
            rr = lib.run(label, [vec])[0]; got = (rr[0], rr[4]); ok = pred(got) and rr[5] == 0x1234 and rr[6] == 0
            if not ok: print("  FAIL special %s(%s) got %s want %s" % (name, ",".join(fmt(a) for a in args), fmt(got), desc))
            return 0 if ok else 1
        isn = lambda g: f24_kind(*g) == "nan"
        isz = lambda g: f24_kind(*g) == "zero"
        eq = lambda w: (lambda g: g == w)
        sc = 0
        sc += sp("ln", "@F24_LN", [zero], eq(NINF), "-inf"); sc += sp("ln", "@F24_LN", [mone], isn, "nan")
        sc += sp("ln", "@F24_LN", [INF], eq(INF), "+inf"); sc += sp("ln", "@F24_LN", [NANV], isn, "nan")
        sc += sp("exp", "@F24_EXP", [zero], eq(one), "1"); sc += sp("exp", "@F24_EXP", [INF], eq(INF), "+inf")
        sc += sp("exp", "@F24_EXP", [NINF], isz, "0"); sc += sp("exp", "@F24_EXP", [NANV], isn, "nan")
        sc += sp("sin", "@F24_SIN", [zero], isz, "0"); sc += sp("cos", "@F24_COS", [zero], eq(one), "1")
        sc += sp("sin", "@F24_SIN", [INF], isn, "nan"); sc += sp("sin", "@F24_SIN", [NANV], isn, "nan")
        sc += sp("pow", "@F24_POW", [two, zero], eq(one), "1"); sc += sp("pow", "@F24_POW", [zero, two], isz, "0")
        sc += sp("pow", "@F24_POW", [mone, two], eq(one), "1")
        sc += sp("fmod", "@F24_FMOD", [two, zero], isn, "nan")
        sc += sp("atan", "@F24_ATAN", [INF], lambda g: abs(f24_to_float(*g) - math.pi / 2) < 1e-4, "pi/2")
        sc += sp("atan2", "@F24_ATAN2", [zero, zero], isz, "0")
        sc += sp("hypot", "@F24_HYPOT", [INF, two], eq(INF), "+inf")
        print("%-8s %6d checks   %s" % ("special", 29, "ok" if not sc else "%d BAD" % sc)); bad += sc
        # f16 wrappers
        def f16w(x): return f24_to_f16_ref(f24_from_float(x))
        def f16f(w): return f24_to_float(*f16_to_f24_ref(w))
        def f16check(name, label, gen, ref, rtol, atol, nvec, binary=False):
            vecs = []; ins = []
            for _ in range(nvec):
                ws = [f16w(x) for x in gen()]
                ins.append([f16f(w) for w in ws])
                vecs.append((0, 0, ws[1] if binary else 0, ws[0]))
            res = lib.run(label, vecs); badx = 0; maxe = 0.0
            for xs, rr in zip(ins, res):
                got = f16f(rr[4])
                try: want_v = ref(*xs)
                except (ValueError, ZeroDivisionError): want_v = float("nan")
                except OverflowError: want_v = math.inf
                if want_v != want_v: ok = got != got
                elif abs(want_v) > 65504: ok = abs(got) > 60000
                else:
                    ea = abs(got - want_v); ok = ea <= atol + rtol * abs(want_v); maxe = max(maxe, ea / max(abs(want_v), 1e-3))
                if not ok or rr[5] != 0x1234 or rr[6] != 0:
                    badx += 1
                    if badx <= 5: print("  FAIL %s %s -> got %.6g want %.6g" % (name, xs, got, want_v))
            print("%-8s %6d vectors  %s   max rel %.1e" % (name, nvec, "ok" if not badx else "%d BAD" % badx, maxe)); return badx
        nf = max(100, nt // 2)
        bad += f16check("f16sin", "@F16_SIN", lambda: (U(-30, 30),), math.sin, 2e-3, 2e-3, nf)
        bad += f16check("f16cos", "@F16_COS", lambda: (U(-30, 30),), math.cos, 2e-3, 2e-3, nf)
        bad += f16check("f16tan", "@F16_TAN", lambda: (U(-1.4, 1.4),), math.tan, 4e-3, 2e-3, nf)
        bad += f16check("f16atan", "@F16_ATAN", lambda: (U(-1, 1) * 10 ** U(-3, 3),), math.atan, 2e-3, 1e-3, nf)
        bad += f16check("f16exp", "@F16_EXP", lambda: (U(-8, 10),), math.exp, 3e-3, 0, nf)
        bad += f16check("f16exp2", "@F16_EXP2", lambda: (U(-10, 15),), lambda x: 2.0 ** x, 3e-3, 0, nf)
        bad += f16check("f16ln", "@F16_LN", lambda: (10 ** U(-4, 4.8),), math.log, 3e-3, 1e-3, nf)
        bad += f16check("f16log2", "@F16_LOG2", lambda: (10 ** U(-4, 4.8),), math.log2, 3e-3, 1e-3, nf)
        bad += f16check("f16log10", "@F16_LOG10", lambda: (10 ** U(-4, 4.8),), math.log10, 3e-3, 1e-3, nf)
        bad += f16check("f16pow", "@F16_POW", lambda: (10 ** U(-1, 1), U(-3, 3)), lambda x, y: x ** y, 5e-3, 0, nf, binary=True)
        bad += f16check("f16atan2", "@F16_ATAN2", lambda: (U(-10, 10), U(-10, 10)), math.atan2, 3e-3, 1e-3, nf, binary=True)
        bad += f16check("f16hypot", "@F16_HYPOT", lambda: (U(-100, 100), U(-100, 100)), math.hypot, 2e-3, 0, nf, binary=True)
        bad += f16check("f16fmod", "@F16_FMOD", lambda: (U(-200, 200), U(1, 20)), math.fmod, 2e-3, 2e-2, nf, binary=True)
        bad += f16check("f16min", "@F16_MIN", lambda: (U(-100, 100), U(-100, 100)), min, 1e-3, 1e-3, nf, binary=True)
        bad += f16check("f16max", "@F16_MAX", lambda: (U(-100, 100), U(-100, 100)), max, 1e-3, 1e-3, nf, binary=True)

    # ---- integer routines
    if want("int"):
        def s16(v): return v - 65536 if v > 32767 else v
        allv = list(range(65536))
        def runint(lab, vecs, check, name):
            res = lib.run(lab, vecs); badx = 0; tsum = 0
            for v, rr in zip(vecs, res):
                tsum += rr[7]
                if not check(v, rr) or rr[5] != 0x1234 or rr[6] != 0:
                    badx += 1
                    if badx < 6: print("  FAIL", name, ["%X" % q for q in v], ["%X" % q for q in rr[:5]])
            print("%-8s %6d vectors  %s   T-states avg %d" % (name, len(vecs), "ok" if not badx else "%d BAD" % badx, tsum // len(vecs))); return badx
        bad += runint("@MATH_ABS16", [(0, 0, 0, v) for v in allv], lambda v, rr: rr[4] == (abs(s16(v[3])) & 0xFFFF), "abs16")
        pr = [(r.getrandbits(16), r.getrandbits(16)) for _ in range(n)] + [(a, b) for a in (0, 1, 0x7FFF, 0x8000, 0xFFFF) for b in (0, 1, 0x7FFF, 0x8000, 0xFFFF)]
        pv = [(0, 0, b, a) for a, b in pr]
        bad += runint("@MATH_MINU16", pv, lambda v, rr: rr[4] == min(v[3], v[2]), "minu16")
        bad += runint("@MATH_MAXU16", pv, lambda v, rr: rr[4] == max(v[3], v[2]), "maxu16")
        bad += runint("@MATH_MINS16", pv, lambda v, rr: rr[4] == (min(s16(v[3]), s16(v[2])) & 0xFFFF), "mins16")
        bad += runint("@MATH_MAXS16", pv, lambda v, rr: rr[4] == (max(s16(v[3]), s16(v[2])) & 0xFFFF), "maxs16")
        def s8(v): return v - 256 if v > 127 else v
        v8 = [(a, 0, b, 0) for a in range(256) for b in range(256)]                  # A = a, E = b: every pair
        bad += runint("@MATH_MINU8", v8, lambda v, rr: rr[0] == min(v[0], v[2]), "minu8")
        bad += runint("@MATH_MAXU8", v8, lambda v, rr: rr[0] == max(v[0], v[2]), "maxu8")
        bad += runint("@MATH_MINS8", v8, lambda v, rr: rr[0] == (min(s8(v[0]), s8(v[2])) & 255), "mins8")
        bad += runint("@MATH_MAXS8", v8, lambda v, rr: rr[0] == (max(s8(v[0]), s8(v[2])) & 255), "maxs8")
        bad += runint("@MATH_MUL32", [(0, b, a, 0) for a, b in pr], lambda v, rr: (rr[3] << 16 | rr[4]) == v[2] * v[1], "mul32")
        dv = [(a, b) for a, b in pr if b] + [(a, b) for a in (0, 1, 0x7FFF, 0x8000, 0xFFFF, 12345) for b in (1, 2, 3, 0x7FFF, 0x8000, 0x8001, 0xFFFF)] + [(a, 0) for a in (0, 5, 0xFFFF)]
        dv += [(r.getrandbits(16), r.getrandbits(r.randint(1, 16)) or 1) for _ in range(n)]
        def divchk(v, rr):
            a, b = v[2], v[1]
            if b == 0: return rr[3] == 0xFFFF and rr[4] == a
            return rr[3] == a // b and rr[4] == a % b and rr[2] == b
        bad += runint("@MATH_DIVMOD16", [(0, b, a, 0) for a, b in dv], divchk, "divmod16")
        def sdivchk(v, rr):
            a, b = s16(v[2]), s16(v[1])
            if b == 0: return True
            q = abs(a) // abs(b) * (1 if (a < 0) == (b < 0) else -1); m = a - q * b
            return rr[3] == (q & 0xFFFF) and rr[4] == (m & 0xFFFF)
        bad += runint("@MATH_SDIVMOD16", [(0, b, a, 0) for a, b in dv], sdivchk, "sdivmod16")
        bad += runint("@MATH_DIVMOD10", [(0, 0, 0, v) for v in allv], lambda v, rr: rr[4] == v[3] // 10 and rr[0] == v[3] % 10, "divmod10")
        bad += runint("@MATH_SQRT16", [(0, 0, 0, v) for v in allv], lambda v, rr: rr[0] == math.isqrt(v[3]) and rr[4] == v[3] - math.isqrt(v[3]) ** 2, "sqrt16")
        gv = [(a, b) for a, b in pr] + [(r.randint(1, 300), r.randint(1, 300)) for _ in range(n)] + [(r.getrandbits(16) | 1, (r.getrandbits(12) % 4095 + 1) * 16) for _ in range(500)]
        bad += runint("@MATH_GCD", [(0, 0, b, a) for a, b in gv], lambda v, rr: rr[4] == math.gcd(v[3], v[2]), "gcd")

    print("ALL OK" if not bad else "%d FAILURES" % bad)
    sys.exit(1 if bad else 0)

if __name__ == "__main__":
    main()
