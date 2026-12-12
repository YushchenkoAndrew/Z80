#!/usr/bin/env python3
"""Does the profitability search (all / none / one at a time) miss a combination of the speculative -O3 transformations that is better?

  python3 tests/interact.py [-v] [--random N] [--seed S]

For a function with k speculative transformations (global promotions, walking pointers) every one of the 2^k masks is built (`--spec f=MASK`),
the estimate (loop weighted T, then bytes, as the compiler compares) and the T-states measured on tools/z80run are taken, and the choice the
compiler makes without `--spec` is compared with the best of all masks: by the estimate (the search is blind to a combination: the compiler's own
criterion) and by the measurement (the combination really is faster: the cost model is wrong, not the search).

  missed       the best mask by estimate is cheaper than the compiler's choice: the search space is too small
  model wrong  the compiler's choice is the best by estimate, but another mask is faster measured: not a search problem

The programs are the shapes in SHAPES put together two or three to a function (every combination, in every order), plus --random N random ones."""
import os, re, subprocess, sys, tempfile, itertools, random
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ZAZY = os.path.join(ROOT, "zazy")
RUN = os.path.join(ROOT, "tools", "z80run")
ASM = os.environ.get("ZAZY_ASM", "/home/claude/work/harness/zasm")
a = sys.argv[1:]
VERBOSE = "-v" in a
DUMP = a[a.index("--dump") + 1] if "--dump" in a else None
NRAND = int(a[a.index("--random") + 1]) if "--random" in a else 0
SEED = int(a[a.index("--seed") + 1]) if "--seed" in a else 1
D = tempfile.mkdtemp(prefix="zazy-in-")

GLOBALS = "uint8_t x; uint8_t y; uint8_t z; uint16_t w; uint16_t big; uint8_t buf[32]; uint8_t buf2[32]; uint8_t t;\n"
# shape name -> loop body for a loop `for (uint8_t i = 0; i < N; i++)`
SHAPES = {
    "x+=i": "x += i;",
    "w+=i": "w += i;",
    "x,y": "x += i; y ^= x;",
    "x,y,z": "x += i; y ^= x; z += y;",
    "x,w": "x += i; w += x;",
    "xor,big": "x ^= i; big += x;",
    "buf[i]": "buf[i] = i;",
    "buf+x": "buf[i] = x; x += i;",
    "buf2[i]": "buf2[i] = buf[i] + 1;",
    "big+=i": "big += i + w;",
}

def build(src, *flags, name="p", run=True):
    p = os.path.join(D, name + ".zz")
    open(p, "w").write(src)
    r = subprocess.run([ZAZY, "--bare", *flags, "--opt-report", "-", "--opt-report-fn", "f", "-o", os.path.join(D, name + ".z80"), p], capture_output=True, text=True)
    if r.returncode: return None, None, None, r.stderr[:200]
    m = re.search(r"Function: f .*?estimated T, loop weighted\s+\d+ -> (\d+).*?code size\s+\d+ -> (\d+)", r.stderr, re.S)
    if not m:
        m = re.search(r"Function: f .*?code size\s+\d+ -> (\d+).*?estimated T, loop weighted\s+\d+ -> (\d+)", r.stderr, re.S)
        est = (int(m.group(2)), int(m.group(1))) if m else (None, None)
    else: est = (int(m.group(1)), int(m.group(2)))
    if not run: return None, est, r.stderr, ""
    s = subprocess.run([ASM, name + ".z80", name + ".bin", name + ".sym"], cwd=D, capture_output=True, text=True)
    if s.returncode: return None, None, None, (s.stdout + s.stderr)[:200]
    o = subprocess.run([RUN, "-m", "50000000", os.path.join(D, name + ".bin")], capture_output=True, text=True)
    t = re.search(r"t=(\d+)", o.stdout + o.stderr)
    return int(t.group(1)), est, r.stderr, ""

def program(loops, n):
    body = "".join("  for (uint8_t i = 0; i < %d; i++) { %s }\n" % (n, SHAPES[s]) for s in loops)
    return GLOBALS + "void f() {\n" + body + "}\nvoid main() { f(); }\n"

def explore(loops, n):
    src = program(loops, n)
    t0, _, _, _ = build(GLOBALS + "void main() { }\n", "-O3", "--spec", "none", name="base")
    tc, ec, rep, err = build(src, "-O3")
    if tc is None: return None
    # the speculative transformations of f: every one is a line with its bit of the --spec mask
    k = len(re.findall(r"\(--spec bit \d+\)", rep))
    if k < 2: return ("single", k)
    rows = []
    for mask in range(1 << k):
        t, est, _, e = build(src, "-O3", "--spec", "f=%d" % mask, name="m")
        if t is None: print("ERR", loops, mask, e); return None
        rows.append((mask, est[0], est[1], t - t0))
    return (k, rows, tc - t0, ec)

def verdict(loops, n):
    r = explore(loops, n)
    if r is None or r[0] == "single": return None
    k, rows, tc, ec = r
    best = min(rows, key=lambda x: (x[1], x[2]))                    # by the compiler's criterion: estimated T, then bytes
    fast = min(rows, key=lambda x: x[3])                            # by the emulator
    chosen = [x for x in rows if (x[1], x[2]) == tuple(ec)]
    ch = chosen[0] if chosen else None
    missed = ch is None or (best[1], best[2]) < (ch[1], ch[2])
    wrong = ch is not None and fast[3] < ch[3] and not missed
    return dict(loops=loops, n=n, k=k, rows=rows, tc=tc, ec=ec, best=best, fast=fast, ch=ch, missed=missed, wrong=wrong)

def search(rows, k, policy):
    """Which mask a search policy ends on, and how many builds it needs (estimate: loop weighted T, then bytes), from the table of all masks.
    current    all, none and (2..4) one at a time, as Compile() does
    exhaustive every mask
    climb      the best of `current`, then flip one bit at a time while that is cheaper (at most k rounds)"""
    est = {m: (e, b) for m, e, b, _ in rows}
    full = (1 << k) - 1
    base = [full, 0] + ([1 << i for i in range(k)] if 2 <= k <= 4 else [])
    if policy == "current": return min(base, key=lambda m: (est[m], m != full)), len(set(base))
    if policy == "exhaustive": return min(est, key=lambda m: (est[m], -m)), 1 << k
    cur = min(base, key=lambda m: (est[m], m != full)); seen = set(base)
    for _ in range(k):
        nb = [cur ^ (1 << i) for i in range(k)]
        seen |= set(nb)
        b = min(nb, key=lambda m: (est[m], m))
        if est[b] < est[cur]: cur = b
        else: break
    return cur, len(seen)

def show(v):
    print("%s  x%d  k=%d  compiler's choice: mask %s (est %s T, measured %d)" % ("  +  ".join(v["loops"]), v["n"], v["k"], v["ch"][0] if v["ch"] else "?", v["ec"][0], v["tc"]))
    for mask, e, b, t in v["rows"]:
        tag = ("  <- chosen" if v["ch"] and mask == v["ch"][0] else "") + ("  <- best by estimate" if mask == v["best"][0] else "") + ("  <- fastest measured" if mask == v["fast"][0] else "")
        print("    mask %-3d est %6d T %4d B   measured %6d T%s" % (mask, e, b, t, tag))

if "--check" in a:
    # The regression check (make test): programs where the best combination is not all, none or one transformation alone. The compiler has to end on the
    # cheapest mask by estimate, which one it is is not fixed here (a change of the cost model may move it), only that it is the exhaustive best and
    # not worse than the old search (all / none / one at a time). Two builds of the same program give the same asm.
    DEMOS = [(["buf[i]", "buf+x", "big+=i"], 16), (["buf+x", "buf2[i]", "big+=i"], 16), (["x,y", "buf[i]", "buf+x"], 16),
             (["buf[i]", "buf+x", "buf2[i]"], 16), (["xor,big", "buf[i]", "buf+x"], 16)]
    bad = 0; combo = 0
    for loops, n in DEMOS:
        v = verdict(loops, n)
        if v is None: print("FAIL %s: no function with 2 transformations" % loops); bad += 1; continue
        old, _ = search(v["rows"], v["k"], "current")
        est = {x[0]: (x[1], x[2]) for x in v["rows"]}
        best = min(est.values())
        if v["ch"] is None or est[v["ch"][0]] != best: bad += 1; print("FAIL %s: the choice is not the best by estimate\n" % loops); show(v)
        if (v["ec"][0], v["ec"][1]) > est[old]: bad += 1; print("FAIL %s: worse than all / none / one at a time" % loops)
        if est[old] > best: combo += 1
        src = program(loops, n)
        open(os.path.join(D, "p.zz"), "w").write(src)
        for q in range(2):
            subprocess.run([ZAZY, "--bare", "-O3", "-o", os.path.join(D, "d%d.z80" % q), os.path.join(D, "p.zz")], capture_output=True)
        if open(os.path.join(D, "d0.z80")).read() != open(os.path.join(D, "d1.z80")).read(): bad += 1; print("FAIL %s: two builds differ" % loops)
    if combo < 3: bad += 1; print("FAIL: only %d of the demonstration programs need a combination (the demonstrations went stale)" % combo)
    print("interact: %d demonstration programs, %d need a combination the old search does not try, %s" % (len(DEMOS), combo, "ok" if not bad else "%d problem(s)" % bad))
    sys.exit(1 if bad else 0)

combos = []
names = list(SHAPES)
for r in (2, 3):
    for c in itertools.combinations(names, r): combos.append(list(c))
if NRAND:
    rnd = random.Random(SEED); combos = [rnd.sample(names, rnd.choice((2, 3, 4, 5))) for _ in range(NRAND)]
    if "--only-random" not in a: pass
ALL = []
missed = wrong = total = 0
pol = {p: [0, 0, 0] for p in ("current", "climb", "exhaustive")}        # programs where it ends on the exhaustive best, sum of builds, sum of estimated T over the programs
bk = {}
for loops in combos:
    for n in ((16,) if not NRAND else (3, 16, 100)):
        v = verdict(loops, n)
        if v is None: continue
        total += 1
        ALL.append(dict(loops=loops, n=n, k=v["k"], rows=v["rows"], ec=v["ec"], tc=v["tc"]))
        best = min(m[1] for m in v["rows"])
        for p in pol:
            m, nb = search(v["rows"], v["k"], p)
            est = {x[0]: x[1] for x in v["rows"]}
            pol[p][0] += est[m] == best; pol[p][1] += nb; pol[p][2] += est[m]
        bk.setdefault(v["k"], 0); bk[v["k"]] += 1
        if v["missed"] or v["wrong"] or VERBOSE: show(v)
        if v["missed"]: missed += 1; print("    ^ MISSED: a combination the search does not try is cheaper by estimate")
        elif v["wrong"]: wrong += 1; print("    ^ the choice is the best by estimate, another mask is faster measured (model, not search)")
if DUMP:
    import json; json.dump(ALL, open(DUMP, "w"))
print("interact: %d programs with 2 or more transformations, search missed the best combination in %d, the model picked a slower mask in %d" % (total, missed, wrong))
print("transformations per function: " + ", ".join("k=%d: %d programs" % (k, n) for k, n in sorted(bk.items())))
for p, (hit, nb, tt) in pol.items():
    print("  search %-11s finds the best estimate in %3d of %d programs, %5.1f builds per program, sum of estimated T %d" % (p, hit, total, nb / max(total, 1), tt))
