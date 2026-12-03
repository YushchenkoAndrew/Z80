// Vector caller for library routines (used by tests/floatlib.py).
//
//   z80call image.bin image.sym < vectors > results
//
// vector line  : LABEL A BC DE HL [IX] [F]       (hex, no prefix)
// result line  : A F BC DE HL IX SPDELTA TSTATES (hex / decimal), one per vector
// The routine is entered through CALL (return address = HALT), the T-state count includes RET but
// not the CALL.  SPDELTA must be 0 for a balanced routine.
#define main z80run_main
#include "z80run.cpp"
#undef main
#include <fstream>
#include <map>
#include <sstream>
#include <iostream>

int main(int argc, char** argv) {
  if (argc < 3) { fprintf(stderr, "usage: z80call image.bin image.sym < vectors\n"); return 2; }
  std::map<std::string, int> syms;
  std::ifstream sf(argv[2]);
  std::string name; int addr;
  while (sf >> name >> addr) syms[name] = addr;
  static Z80 base;
  memset(base.mem, 0, sizeof base.mem);
  FILE* f = fopen(argv[1], "rb");
  if (!f) { fprintf(stderr, "cannot open %s\n", argv[1]); return 2; }
  size_t n = fread(base.mem, 1, 0x10000, f); (void)n; fclose(f);
  static Z80 c;
  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream is(line);
    std::string lab; unsigned a = 0, bc = 0, de = 0, hl = 0, ix = 0, fl = 0;
    is >> lab >> std::hex >> a >> bc >> de >> hl;
    if (!(is >> ix)) ix = 0;
    if (!(is >> fl)) fl = 0;
    auto it = syms.find(lab);
    if (it == syms.end()) { fprintf(stderr, "unknown label %s\n", lab.c_str()); return 2; }
    memcpy(c.mem, base.mem, sizeof c.mem);
    c.halted = false; c.tstates = 0; c.steps = 0;
    c.A = a; c.F = fl; c.setBC(bc); c.setDE(de); c.setHL(hl); c.IX = ix; c.IY = 0x1234;
    c.SP = 0x5000 - 2;
    c.mem[0x3FF0] = 0x76; c.mem[c.SP] = 0xF0; c.mem[c.SP + 1] = 0x3F;
    c.PC = it->second;
    unsigned minsp = c.SP;
    while (!c.halted && c.steps < 200000) { c.step(); if (c.SP < minsp) minsp = c.SP; }
    if (!c.halted) { printf("TIMEOUT\n"); continue; }
    int spd = (int)c.SP - (0x5000 - 2) - 2;               // after RET the SP is one word higher; HALT does not move it
    printf("%02X %02X %04X %04X %04X %04X %d %llu %d\n", c.A, c.F, c.BC(), c.DE(), c.HL(), c.IX, spd, (unsigned long long)(c.tstates - 4), (int)(0x5000 - 2 - minsp));
  }
  return 0;
}
