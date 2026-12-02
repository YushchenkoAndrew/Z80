// Cycle counter / checker for the runtime routines of zazy.
//
//   z80bench image.bin image.sym [routine ...]
//
// The image must contain the routines (assemble a file that INCLUDEs them, see tests/bench.py).
// Every routine is called through CALL with many inputs on the Z80 core of z80run, the result is
// compared against a C reference and the T-states (real clock cycles, CALL excluded, RET included)
// are summed up as min / avg / max for two input populations: "u8" (operands below 256, what
// firmware mostly multiplies) and "u16" (uniform random 16 bit operands).
#define main z80run_main
#include "z80run.cpp"
#undef main

#include <fstream>
#include <map>
#include <random>

static std::map<std::string, int> syms;

static uint64_t runRoutine(Z80& c, int addr) {
  c.halted = false;
  c.SP = 0x5000 - 2;
  c.mem[0x3FF0] = 0x76;                                 // HALT, the return address
  c.mem[c.SP] = 0xF0; c.mem[c.SP + 1] = 0x3F;
  c.PC = addr;
  uint64_t t0 = c.tstates;
  for (int i = 0; i < 100000 && !c.halted; i++) c.step();
  if (!c.halted) { fprintf(stderr, "routine did not return\n"); exit(2); }
  return c.tstates - t0 - 4;                            // minus the HALT that stops the run
}

struct Stat {
  uint64_t n = 0, sum = 0, mn = ~0ull, mx = 0; long bad = 0;
  void add(uint64_t t) { n++; sum += t; if (t < mn) mn = t; if (t > mx) mx = t; }
  void print(const char* what) const {
    if (!n) return;
    printf("    %-5s min %5llu  avg %7.1f  max %5llu  (%llu calls)\n", what, (unsigned long long)mn, (double)sum / n, (unsigned long long)mx, (unsigned long long)n);
  }
};

struct Bench {
  Z80 c;
  std::string name;
  Stat small, big;
  long bad = 0;
  std::string firstBad;

  void fail(const char* msg, long a, long b, long got, long want) {
    bad++;
    if (firstBad.empty()) { char buf[200]; snprintf(buf, sizeof buf, "%s: inputs %ld,%ld got %ld want %ld", msg, a, b, got, want); firstBad = buf; }
  }
};

static void resetRegs(Z80& c) {
  c.A = c.B = c.C = c.D = c.E = c.H = c.L = 0; c.F = 0; c.IX = 0x1234; c.IY = 0x5678;
}

int main(int argc, char** argv) {
  if (argc < 3) { fprintf(stderr, "usage: z80bench image.bin image.sym [routine ...]\n"); return 2; }
  static Z80 base;
  memset(base.mem, 0, sizeof base.mem);
  FILE* f = fopen(argv[1], "rb"); if (!f) { perror("bin"); return 2; }
  if (fread(base.mem, 1, 0x10000, f) == 0) { fprintf(stderr, "empty image\n"); return 2; }
  fclose(f);
  std::ifstream dummy;
  f = fopen(argv[2], "r"); if (!f) { perror("sym"); return 2; }
  char line[256]; char nm[200]; int ad;
  while (fgets(line, sizeof line, f)) if (sscanf(line, "%199s %i", nm, &ad) == 2) syms[nm] = ad;
  fclose(f);

  std::vector<std::string> want(argv + 3, argv + argc);
  std::mt19937 rng(12345);
  int rc = 0;

  auto has = [&](const char* label) { return syms.count(label) > 0; };
  auto wanted = [&](const char* label) {
    if (!has(label)) return false;
    if (want.empty()) return true;
    for (auto& w : want) if (w == label) return true;
    return false;
  };
  auto report = [&](Bench& b, const char* label, const char* ranges) {
    printf("%-14s %s\n", label, b.bad ? "FAIL" : "ok");
    b.small.print("small"); b.big.print("u16");
    if (b.bad) { printf("    %ld wrong results, first: %s\n", b.bad, b.firstBad.c_str()); rc = 1; }
    (void)ranges;
  };
  auto fresh = [&](Bench& b) { memcpy(b.c.mem, base.mem, sizeof base.mem); b.c.tstates = 0; };

  // ---- A * E -> A (low 8 bits), HL unaffected
  if (wanted("@ZZ_MUL8")) {
    Bench b; fresh(b);
    for (int a = 0; a < 256; a++) for (int e = 0; e < 256; e++) {
      resetRegs(b.c); b.c.A = a; b.c.E = e; b.c.H = 0xAB; b.c.L = 0xCD;
      uint64_t t = runRoutine(b.c, syms["@ZZ_MUL8"]);
      if (b.c.A != ((a * e) & 255)) b.fail("mul8", a, e, b.c.A, (a * e) & 255);
      if (b.c.HL() != 0xABCD) b.fail("mul8 HL clobbered", a, e, b.c.HL(), 0xABCD);
      (a < 16 || e < 16 ? b.small : b.big).add(t);
    }
    report(b, "@ZZ_MUL8", "");
  }
  // ---- A * E -> HL (full 16 bit product), A and BC unaffected
  if (wanted("@ZZ_MUL8W")) {
    Bench b; fresh(b);
    for (int a = 0; a < 256; a++) for (int e = 0; e < 256; e++) {
      resetRegs(b.c); b.c.A = a; b.c.E = e; b.c.B = 0x12; b.c.C = 0x34;
      uint64_t t = runRoutine(b.c, syms["@ZZ_MUL8W"]);
      if (b.c.HL() != a * e) b.fail("mul8w", a, e, b.c.HL(), a * e);
      if (b.c.A != a || b.c.BC() != 0x1234) b.fail("mul8w clobbered A/BC", a, e, b.c.A, a);
      (a < 16 || e < 16 ? b.small : b.big).add(t);
    }
    report(b, "@ZZ_MUL8W", "");
  }
  // ---- HL * DE -> HL (low 16 bits)
  auto mul16 = [&](const char* label, bool onlyLow8Ok) {
    Bench b; fresh(b);
    auto one = [&](uint32_t x, uint32_t y, bool small) {
      resetRegs(b.c); b.c.setHL(x); b.c.setDE(y);
      uint64_t t = runRoutine(b.c, syms[label]);
      uint16_t want = (x * y) & 0xFFFF;
      if (b.c.HL() != want) b.fail("mul16", x, y, b.c.HL(), want);
      (small ? b.small : b.big).add(t);
    };
    for (int x = 0; x < 256; x++) for (int y = 0; y < 256; y++) one(x, y, true);
    for (int i = 0; i < 200000; i++) one(rng() & 0xFFFF, rng() & 0xFFFF, false);
    uint32_t edge[] = {0, 1, 2, 3, 0x7F, 0x80, 0xFF, 0x100, 0x101, 0x1FF, 0x7FFF, 0x8000, 0xFFFE, 0xFFFF, 0x5555, 0xAAAA};
    for (uint32_t x : edge) for (uint32_t y : edge) one(x, y, false);
    (void)onlyLow8Ok;
    report(b, label, "");
  };
  if (wanted("@ZZ_MUL16")) mul16("@ZZ_MUL16", false);

  // ---- D / E -> D, A remainder; BC, HL, E unaffected
  if (wanted("@ZZ_DIV8")) {
    Bench b; fresh(b);
    for (int d = 0; d < 256; d++) for (int e = 1; e < 256; e++) {
      resetRegs(b.c); b.c.D = d; b.c.E = e; b.c.B = 0x12; b.c.C = 0x34; b.c.H = 0xAB; b.c.L = 0xCD;
      uint64_t t = runRoutine(b.c, syms["@ZZ_DIV8"]);
      if (b.c.D != d / e || b.c.A != d % e) b.fail("div8", d, e, b.c.D, d / e);
      if (b.c.E != e || b.c.BC() != 0x1234 || b.c.HL() != 0xABCD) b.fail("div8 clobbered", d, e, 0, 0);
      b.big.add(t);
    }
    report(b, "@ZZ_DIV8", "");
  }
  // ---- HL / E -> HL, A remainder; BC, DE unaffected
  if (wanted("@ZZ_DIV16x8")) {
    Bench b; fresh(b);
    auto one = [&](uint32_t x, uint32_t e, bool small) {
      resetRegs(b.c); b.c.setHL(x); b.c.setDE(0x5500 | e); b.c.setBC(0x1234);
      uint64_t t = runRoutine(b.c, syms["@ZZ_DIV16x8"]);
      if (b.c.HL() != x / e || b.c.A != x % e) b.fail("div16x8", x, e, b.c.HL(), x / e);
      if (b.c.DE() != (0x5500 | e) || b.c.BC() != 0x1234) b.fail("div16x8 clobbered", x, e, 0, 0);
      (small ? b.small : b.big).add(t);
    };
    for (int x = 0; x < 256; x++) for (int e = 1; e < 256; e++) one(x, e, true);
    for (int i = 0; i < 300000; i++) one(rng() & 0xFFFF, 1 + (rng() % 255), false);
    for (uint32_t x : {0u, 1u, 255u, 256u, 257u, 0x7FFFu, 0x8000u, 0xFFFEu, 0xFFFFu}) for (int e = 1; e < 256; e++) one(x, e, false);
    report(b, "@ZZ_DIV16x8", "");
  }
  // ---- HL / DE -> HL quotient, DE remainder (unsigned)
  if (wanted("@ZZ_DIVU16")) {
    Bench b; fresh(b);
    auto one = [&](uint32_t x, uint32_t y, bool small) {
      resetRegs(b.c); b.c.setHL(x); b.c.setDE(y);
      uint64_t t = runRoutine(b.c, syms["@ZZ_DIVU16"]);
      if (b.c.HL() != x / y || b.c.DE() != x % y) b.fail("divu16", x, y, b.c.HL() | (b.c.DE() << 16), (x / y) | ((x % y) << 16));
      (small ? b.small : b.big).add(t);
    };
    for (int x = 0; x < 256; x++) for (int y = 1; y < 256; y++) one(x, y, true);
    for (int i = 0; i < 200000; i++) { uint32_t y = rng() & 0xFFFF; if (!y) y = 1; one(rng() & 0xFFFF, y, false); }
    for (int i = 0; i < 100000; i++) { uint32_t y = (rng() & 0xFF) + 1; one(rng() & 0xFFFF, y, false); }     // 16 bit / small divisor
    uint32_t edge[] = {0, 1, 2, 3, 7, 10, 0x7F, 0x80, 0xFF, 0x100, 0x101, 0x7FFF, 0x8000, 0xFFFE, 0xFFFF};
    for (uint32_t x : edge) for (uint32_t y : edge) if (y) one(x, y, false);
    report(b, "@ZZ_DIVU16", "");
  }
  // ---- signed
  if (wanted("@ZZ_DIVS16")) {
    Bench b; fresh(b);
    auto one = [&](int x, int y, bool small) {
      resetRegs(b.c); b.c.setHL((uint16_t)x); b.c.setDE((uint16_t)y);
      uint64_t t = runRoutine(b.c, syms["@ZZ_DIVS16"]);
      int q = x / y, r = x % y;
      if ((int16_t)b.c.HL() != (int16_t)q || (int16_t)b.c.DE() != (int16_t)r) b.fail("divs16", x, y, (int16_t)b.c.HL(), q);
      (small ? b.small : b.big).add(t);
    };
    for (int x = -128; x < 128; x++) for (int y = -128; y < 128; y++) if (y) one(x, y, true);
    for (int i = 0; i < 200000; i++) { int y = (int16_t)(rng() & 0xFFFF); if (!y) y = 1; int x = (int16_t)(rng() & 0xFFFF); if (x == -32768 && y == -1) continue; one(x, y, false); }
    report(b, "@ZZ_DIVS16", "");
  }

  // ---- the hand written routines of Math.z80, measured the same way for comparison
  if (wanted("@MUL16x8")) {       // HL * A -> HL
    Bench b; fresh(b);
    for (int x = 0; x < 256; x++) for (int a = 0; a < 256; a++) {
      resetRegs(b.c); b.c.setHL(x); b.c.A = a;
      uint64_t t = runRoutine(b.c, syms["@MUL16x8"]);
      if (b.c.HL() != x * a) b.fail("mul16x8", x, a, b.c.HL(), x * a);
      b.small.add(t);
    }
    report(b, "@MUL16x8", "");
  }
  if (wanted("@DIV8")) {          // D / E -> D, A remainder
    Bench b; fresh(b);
    for (int d = 0; d < 256; d++) for (int e = 1; e < 256; e++) {
      resetRegs(b.c); b.c.D = d; b.c.E = e;
      uint64_t t = runRoutine(b.c, syms["@DIV8"]);
      if (b.c.D != d / e || b.c.A != d % e) b.fail("div8", d, e, b.c.D, d / e);
      b.small.add(t);
    }
    report(b, "@DIV8", "");
  }
  if (wanted("@DIV16x8")) {       // HL / A -> HL, A remainder (A < 128)
    Bench b; fresh(b);
    for (int i = 0; i < 200000; i++) {
      uint32_t x = rng() & 0xFFFF, a = 1 + (rng() % 127);
      resetRegs(b.c); b.c.setHL(x); b.c.A = a;
      uint64_t t = runRoutine(b.c, syms["@DIV16x8"]);
      if (b.c.HL() != x / a || b.c.A != x % a) b.fail("div16x8", x, a, b.c.HL(), x / a);
      b.big.add(t);
    }
    report(b, "@DIV16x8", "");
  }
  return rc;
}
