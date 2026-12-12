// The compiler's instruction cost model (Opt::tstates / Opt::bytesOf) for the instructions on stdin, for tests/costmodel.py.
//   input line:   N|OP|A|B            a normal instruction            e.g.  N|LD|A|(IX+3)
//                 J|OP|COND|LABEL     a branch (JR / JP / DJNZ)       e.g.  J|JR|NZ|L1   (COND empty = unconditional)
//   output line:  T BYTES             T = model T-states, BYTES = model size
//   A block of code (for the loop weights): lines  L|label  (a label)  and the two above, then  W  prints  `W weighted once bytes`
//   (Opt::weighted: loop weighted T, T of one pass, bytes of the whole block) and starts a new block.
#include "../src/Codegen/Opt.h"
#include <iostream>
#include <sstream>
using namespace Zazy;
int main() {
  std::string line;
  std::vector<Ins> block;
  while (std::getline(std::cin, line)) {
    if (line == "W") {
      int b = 0;
      const int t = Opt::weighted(block, &b), once = Opt::weighted(block, nullptr, true);
      printf("W %d %d %d\n", t, once, b);
      block.clear();
      continue;
    }
    std::vector<std::string> f;
    std::stringstream ss(line);
    std::string x;
    while (std::getline(ss, x, '|')) f.push_back(x);
    while (f.size() < 4) f.push_back("");
    Ins c;
    c.op = f[1];
    if (f[0] == "L") { c.kind = Ins::LABEL; c.op = f[1]; block.push_back(c); continue; }
    if (f[0] == "J") { c.kind = Ins::BRANCH; c.a = f[2]; c.b = f[3]; }
    else { c.kind = Ins::NORMAL; c.a = f[2]; c.b = f[3]; }
    block.push_back(c);
    printf("%d %d\n", Opt::tstates(c), Opt::bytesOf(c));
  }
  return 0;
}
