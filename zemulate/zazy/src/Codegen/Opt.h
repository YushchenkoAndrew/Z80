#pragma once
#include <bitset>
#include <set>
#include <algorithm>
#include "Ins.h"

namespace Zazy {

/**
 * Liveness based optimiser for the instruction list of one function (-O1 / -O2).
 *
 * The ideas are those of MDLZ80Optimizer (Santiago Ontanon, Apache License 2.0,
 * https://github.com/santiontanon/mdlz80optimizer): a rewrite may only fire when the registers and flags
 * it changes are "not used after" it. peephole() in Ins.h cannot know that, so this pass computes it:
 *
 *   effects()   which registers / flags / memory an instruction reads and writes
 *   liveness()  backward data flow over the branch graph of the function
 *   passes      dead instruction removal, redundant load removal (known register / frame slot contents),
 *               strength reductions that need dead flags, jump threading, loop inversion (-O2), shift runs (-O2)
 *
 * Everything unknown is treated as "reads everything, writes nothing, may not be removed", a function with
 * raw asm in it is left alone, and IX / IY / SP are never touched.
 */
namespace Opt {

using M = uint32_t;
enum : M { rA = 1, rB = 2, rC = 4, rD = 8, rE = 16, rH = 32, rL = 64, fC = 1u << 8, fZ = 1u << 9, fS = 1u << 10, fP = 1u << 11, fH = 1u << 12 };
const M REG8 = 0x7F, FLG = fC | fZ | fS | fP | fH, ALL = REG8 | FLG;
const M IYB = 1u << 13;                                        // in a callee's clobber set: it touches IY

inline int regIndex(const std::string& s) {
  static const char* n[] = {"A", "B", "C", "D", "E", "H", "L"};
  for (int i = 0; i < 7; i++) if (s == n[i]) return i;
  return -1;
}
inline M bitOf(int idx) { return 1u << idx; }

struct Opd {
  enum K { NONE, R8, R16, IND, IDX, MEM, IMM, SPEC } k = NONE;
  M regs = 0;                                    // registers read to form / hold the operand
  int r8 = -1;                                   // R8: register index
};

inline Opd parseOpd(const std::string& s) {
  Opd o;
  if (s.empty()) return o;
  int ri = regIndex(s);
  if (ri >= 0) { o.k = Opd::R8; o.regs = bitOf(ri); o.r8 = ri; return o; }
  if (s == "BC") { o.k = Opd::R16; o.regs = rB | rC; return o; }
  if (s == "DE") { o.k = Opd::R16; o.regs = rD | rE; return o; }
  if (s == "HL") { o.k = Opd::R16; o.regs = rH | rL; return o; }
  if (s == "AF") { o.k = Opd::R16; o.regs = rA | FLG; return o; }
  if (s[0] == '~') { o.k = Opd::SPEC; return o; }               // a variable in IY / IYH / IYL (#pragma reg, spelled ~IY ~IYH ~IYL until the code is written)
  if (s == "SP" || s == "IX" || s == "IY" || s == "AF'" || s == "IXH" || s == "IXL" || s == "IYH" || s == "IYL" || s == "I" || s == "R") { o.k = Opd::SPEC; return o; }
  if (s[0] == '(' && s.back() == ')') {
    std::string in = s.substr(1, s.size() - 2);
    if (in == "HL") { o.k = Opd::IND; o.regs = rH | rL; return o; }
    if (in == "BC") { o.k = Opd::IND; o.regs = rB | rC; return o; }
    if (in == "DE") { o.k = Opd::IND; o.regs = rD | rE; return o; }
    if (in == "SP" || in == "C") { o.k = Opd::SPEC; return o; }
    if (in.compare(0, 2, "IX") == 0 || in.compare(0, 2, "IY") == 0) { o.k = Opd::IDX; return o; }
    o.k = Opd::MEM; return o;
  }
  o.k = Opd::IMM;
  return o;
}

inline bool parseNum(const std::string& s, int& v) {
  if (s.empty()) return false;
  char* e = nullptr;
  long x = strtol(s.c_str(), &e, 0);
  if (*e) return false;
  v = (int)x;
  return true;
}

struct Eff {
  M rd = 0, wr = 0;
  bool memRd = false, memWr = false;
  bool side = false;                             // may not be removed even when its results are dead
  bool unknown = false;                          // reads everything, forgets everything
};

inline M condFlags(const std::string& cc) {
  if (cc == "Z" || cc == "NZ") return fZ;
  if (cc == "C" || cc == "NC") return fC;
  if (cc == "P" || cc == "M") return fS;
  if (cc == "PE" || cc == "PO") return fP;
  return FLG;
}
inline std::string invCond(const std::string& cc) {
  static const std::map<std::string, std::string> m = {{"Z", "NZ"}, {"NZ", "Z"}, {"C", "NC"}, {"NC", "C"}, {"P", "M"}, {"M", "P"}, {"PE", "PO"}, {"PO", "PE"}};
  auto it = m.find(cc);
  return it == m.end() ? "" : it->second;
}

inline bool isIndexed(const Opd& o) { return o.k == Opd::IDX; }
inline bool isHalfVar(const std::string& s) {                                              // 8 bit variable in a half of IY, or in B' C' D' E' H' L' (#pragma reg)
  return s == "~IYH" || s == "~IYL" || (s.size() == 3 && s[0] == '~' && s[2] == '\'');
}

inline Eff effects0(const Ins& c) {
  Eff e;
  if (c.kind == Ins::LABEL) return e;
  if (c.kind == Ins::RAW) { e.unknown = true; e.side = true; e.rd = ALL; e.wr = ALL; e.memRd = e.memWr = true; return e; }   // a black box
  if (c.kind == Ins::BRANCH) {
    if (!c.a.empty()) e.rd = condFlags(c.a);
    if (c.op == "DJNZ") { e.rd |= rB; e.wr |= rB; }
    e.side = true;
    return e;
  }
  const std::string& o = c.op;
  Opd a = parseOpd(c.a), b = parseOpd(c.b);
  auto unknown = [&]() { e.unknown = true; e.side = true; e.rd = ALL; return e; };
  auto readOpd = [&](const Opd& x) {
    e.rd |= x.regs;
    if (x.k == Opd::IND || x.k == Opd::IDX || x.k == Opd::MEM) e.memRd = true;
    if (x.k == Opd::IND || x.k == Opd::MEM) e.side = true;           // may be a memory mapped port: a read is never dropped
  };

  if (o == "NOP") return e;
  if (o == "LD") {
    if (a.k == Opd::SPEC) { e.side = true; e.rd = b.regs; return e; }                    // LD SP,HL / LD IX,nn / LD SP,IX
    if (isHalfVar(c.b) && a.k == Opd::R8) { e.wr = a.regs; return e; }                    // LD A,IYL: reads a variable, nothing else
    if (b.k == Opd::SPEC) { if (a.k == Opd::MEM || a.k == Opd::IND || a.k == Opd::IDX) { e.side = true; e.memWr = true; e.rd = a.regs; return e; } return unknown(); }
    if (a.k == Opd::R8 || a.k == Opd::R16) {
      e.wr = a.regs;
      if (a.k == Opd::R16 && a.regs & rA) return unknown();
      readOpd(b);
      return e;
    }
    if (a.k == Opd::IND || a.k == Opd::IDX || a.k == Opd::MEM) {
      e.rd |= a.regs; e.memWr = true; e.side = true;
      readOpd(Opd{b.k == Opd::IMM ? Opd::NONE : b.k, b.regs, b.r8});
      return e;
    }
    return unknown();
  }
  if (o == "PUSH") { e.side = true; e.rd = a.regs; if (a.k == Opd::SPEC) e.rd = 0; return e; }
  if (o == "POP") { e.side = true; e.wr = a.regs; return e; }
  if (o == "EX") {
    if (c.a == "DE" && c.b == "HL") { e.rd = e.wr = rD | rE | rH | rL; return e; }
    if (c.a == "(SP)" && c.b == "HL") { e.rd = e.wr = rH | rL; e.side = true; e.memRd = e.memWr = true; return e; }
    return unknown();
  }
  if (o == "INC" || o == "DEC") {
    if (a.k == Opd::R8) { e.rd = e.wr = a.regs; e.wr |= fZ | fS | fP | fH; return e; }
    if (a.k == Opd::R16) { e.rd = e.wr = a.regs; return e; }
    if (a.k == Opd::IND || a.k == Opd::IDX || a.k == Opd::MEM) { e.rd = a.regs; e.memRd = e.memWr = true; e.side = true; e.wr = fZ | fS | fP | fH; return e; }
    if (a.k == Opd::SPEC) { e.side = true; if (isHalfVar(c.a)) e.wr = fZ | fS | fP | fH; return e; }       // INC IYL sets flags, INC IY does not
    return unknown();
  }
  if (o == "ADD" || o == "ADC" || o == "SBC") {
    bool carryIn = o != "ADD";
    if (c.a == "A") {
      e.rd = rA | (carryIn ? fC : 0); readOpd(b); e.wr = rA | FLG; return e;
    }
    if (c.a == "HL") {
      e.rd = rH | rL | b.regs | (carryIn ? fC : 0); e.wr = rH | rL | (carryIn ? FLG : (fC | fH));
      if (b.k == Opd::SPEC) { e.rd = ALL; }
      return e;
    }
    if (c.a == "IX" || c.a == "IY" || c.a == "~IY") { e.side = true; e.rd = b.regs; e.wr = fC | fH; return e; }
    return unknown();
  }
  if ((o == "XOR" || o == "SUB") && c.a == "A") { e.wr = FLG | rA; return e; }                 // XOR A / SUB A: zero, whatever A was
  if (o == "SUB" || o == "AND" || o == "OR" || o == "XOR" || o == "CP") {
    e.rd = rA; readOpd(a);
    e.wr = FLG | (o == "CP" ? 0 : rA);
    return e;
  }
  if (o == "NEG") { e.rd = rA; e.wr = rA | FLG; return e; }
  if (o == "CPL") { e.rd = rA; e.wr = rA | fH; return e; }
  if (o == "DAA") { e.rd = rA | FLG; e.wr = rA | FLG; return e; }
  if (o == "SCF") { e.wr = fC | fH; return e; }
  if (o == "CCF") { e.rd = fC; e.wr = fC | fH; return e; }
  if (o == "RLCA" || o == "RRCA") { e.rd = rA; e.wr = rA | fC | fH; return e; }
  if (o == "RLA" || o == "RRA") { e.rd = rA | fC; e.wr = rA | fC | fH; return e; }
  if (o == "RLC" || o == "RRC" || o == "RL" || o == "RR" || o == "SLA" || o == "SRA" || o == "SRL" || o == "SLL") {
    bool cin = o == "RL" || o == "RR";
    if (a.k == Opd::R8) { e.rd = a.regs | (cin ? fC : 0); e.wr = a.regs | FLG; return e; }
    if (a.k == Opd::IND || a.k == Opd::IDX) { e.rd = a.regs | (cin ? fC : 0); e.wr = FLG; e.memRd = e.memWr = true; e.side = true; return e; }
    return unknown();
  }
  if (o == "BIT") {
    e.wr = fZ | fS | fP | fH;
    if (b.k == Opd::R8) { e.rd = b.regs; return e; }
    if (b.k == Opd::IND || b.k == Opd::IDX) { e.rd = b.regs; e.memRd = true; return e; }
    return unknown();
  }
  if (o == "SET" || o == "RES") {
    if (b.k == Opd::R8) { e.rd = e.wr = b.regs; return e; }
    if (b.k == Opd::IND || b.k == Opd::IDX) { e.rd = b.regs; e.memRd = e.memWr = true; e.side = true; return e; }
    return unknown();
  }
  if (o == "CALL" || o == "RST") {
    e.side = true;
    e.rd = c.usesKnown ? c.uses : REG8;
    e.wr = FLG;                                  // the generated code never keeps flags across a call
    e.memRd = e.memWr = true;
    return e;
  }
  if (o == "RET" || o == "RETI" || o == "RETN") { e.side = true; return e; }       // handled by the graph
  if (o == "JP") { e.side = true; e.rd = (c.a == "(HL)" && c.b.empty()) ? (rH | rL) : ALL; return e; }
  if (o == "DW") { e.side = true; return e; }                                      // a table of addresses: no registers, never removed
  if (o == "DI" || o == "EI" || o == "HALT") { e.side = true; return e; }
  return unknown();
}

inline Eff effects(const Ins& c) {
  Eff e = effects0(c);
  if (c.vol) e.side = true;                      // a volatile access is an effect of its own
  return e;
}

// ---------------------------------------------------------------------------------------------- liveness
struct Graph {
  std::vector<Eff> eff;
  std::vector<M> out;                            // live after instruction i
  std::vector<std::vector<int>> succ;
  std::vector<M> exitLive;
  std::map<std::string, int> labelAt;
};

inline void liveness(const std::vector<Ins>& v, M retLive, Graph& g) {
  const int n = (int)v.size();
  g.eff.assign(n, Eff());
  g.out.assign(n, 0);
  g.succ.assign(n, {});
  g.exitLive.assign(n, 0);
  g.labelAt.clear();
  for (int i = 0; i < n; i++) if (v[i].kind == Ins::LABEL) g.labelAt[v[i].op] = i;
  for (int i = 0; i < n; i++) {
    const Ins& c = v[i];
    g.eff[i] = effects(c);
    if (c.kind == Ins::LABEL) { if (i + 1 < n) g.succ[i].push_back(i + 1); continue; }
    if (c.kind == Ins::BRANCH) {
      auto it = g.labelAt.find(c.b);
      if (it != g.labelAt.end()) g.succ[i].push_back(it->second); else g.exitLive[i] = ALL;
      if ((!c.a.empty() || c.op == "DJNZ") && i + 1 < n) g.succ[i].push_back(i + 1);
      continue;
    }
    if (c.kind == Ins::RAW) { g.exitLive[i] = ALL; if (i + 1 < n) g.succ[i].push_back(i + 1); continue; }
    if (c.op == "RET" || c.op == "RETI" || c.op == "RETN") {
      g.exitLive[i] = retLive;
      if (!c.a.empty()) { g.eff[i].rd |= condFlags(c.a); if (i + 1 < n) g.succ[i].push_back(i + 1); }
      continue;
    }
    int tb = i + 1;
    while (c.op == "JP" && tb < n && v[tb].kind == Ins::LABEL) tb++;                  // (the table's own label)
    if (c.op == "JP" && c.a == "(HL)" && c.b.empty() && tb < n && v[tb].kind == Ins::NORMAL && v[tb].op == "DW") {      // a switch table: every label in it is a successor
      bool all = true;
      for (int j = tb; j < n && v[j].kind == Ins::NORMAL && v[j].op == "DW"; j++) {
        std::string name;
        for (char ch : v[j].a + ",") {
          if (ch == ',' || ch == ' ') {
            if (name.empty()) continue;
            auto it = g.labelAt.find(name);
            if (it != g.labelAt.end()) g.succ[i].push_back(it->second); else all = false;
            name.clear();
          } else name += ch;
        }
      }
      g.exitLive[i] = all ? 0 : ALL;
      continue;
    }
    if (c.op == "JP") { g.exitLive[i] = ALL; if (!c.b.empty() && i + 1 < n) g.succ[i].push_back(i + 1); continue; }
    if (i + 1 < n) g.succ[i].push_back(i + 1); else g.exitLive[i] = retLive;
  }
  std::vector<M> in(n, 0);
  bool changed = true;
  int rounds = 0;
  while (changed && rounds++ < 200) {
    changed = false;
    for (int i = n - 1; i >= 0; i--) {
      M o = g.exitLive[i];
      for (int s : g.succ[i]) o |= in[s];
      M ni = (o & ~g.eff[i].wr) | g.eff[i].rd;
      if (g.eff[i].unknown) ni = ALL;
      if (o != g.out[i] || ni != in[i]) { g.out[i] = o; in[i] = ni; changed = true; }
    }
  }
}

// ---------------------------------------------------------------------------------------------- helpers
inline bool isOp(const Ins& c, const char* op) { return c.kind == Ins::NORMAL && c.op == op; }
inline Ins mk(const char* op, const std::string& a = "", const std::string& b = "", const std::string& cmt = "") {
  Ins i; i.op = op; i.a = a; i.b = b; i.cmt = cmt; return i;
}

/**
 * A line of an `asm { }` block that the optimiser can treat as a black box: one plain instruction (no label, no jump, no
 * `RET`) that does not touch IX / IY / SP, so it cannot reach the frame or the stack frame logic. A `CALL` is fine, it is a call
 * like any other. Everything else (labels, jumps, `{local}` which becomes `IX+n`, directives) keeps the whole function as written.
 */
inline bool rawSafe(const Ins& c) {
  if (c.kind != Ins::RAW) return true;
  std::string t = c.op;
  auto sc = t.find(';');
  if (sc != std::string::npos) t.erase(sc);
  size_t b = t.find_first_not_of(" \t\r");
  if (b == std::string::npos) return true;                                // blank / comment only
  t = t.substr(b);
  if (t.find(':') != std::string::npos) return false;                     // a label
  size_t sp = t.find_first_of(" \t");
  std::string m = t.substr(0, sp), rest = sp == std::string::npos ? "" : t.substr(sp);
  for (auto& ch : m) ch = (char)toupper((unsigned char)ch);
  static const std::set<std::string> plain = {"LD", "ADD", "ADC", "SUB", "SBC", "AND", "OR", "XOR", "CP", "INC", "DEC", "CPL", "NEG", "CCF", "SCF", "NOP",
    "DAA", "RLA", "RRA", "RLCA", "RRCA", "RL", "RR", "RLC", "RRC", "SLA", "SRA", "SRL", "SLL", "BIT", "SET", "RES", "IN", "OUT", "EXX", "EX", "LDI", "LDIR",
    "LDD", "LDDR", "CPI", "CPIR", "CPD", "CPDR", "DI", "EI", "IM", "RLD", "RRD", "PUSH", "POP", "CALL"};
  if (!plain.count(m)) return false;
  std::string tok;
  for (size_t i = 0; i <= rest.size(); i++) {
    char ch = i < rest.size() ? rest[i] : ' ';
    if (isalnum((unsigned char)ch) || ch == '_' || ch == '@' || ch == '.' || ch == '\'') { tok += (char)toupper((unsigned char)ch); continue; }
    if (tok == "IX" || tok == "IY" || tok == "SP" || tok == "IXH" || tok == "IXL" || tok == "IYH" || tok == "IYL") return false;
    tok.clear();
  }
  return true;
}

/** a function with raw asm that is not a black box (labels, jumps, IX ...) is left alone */
inline bool optimisable(const std::vector<Ins>& v) {
  for (auto& c : v) if (!rawSafe(c)) return false;
  return true;
}

// ---------------------------------------------------------------------------------------------- pass 1: dead instructions
inline bool deadInstructions(std::vector<Ins>& v, M retLive) {
  Graph g;
  liveness(v, retLive, g);
  std::vector<Ins> o;
  bool changed = false;
  for (size_t i = 0; i < v.size(); i++) {
    const Eff& e = g.eff[i];
    if (v[i].kind == Ins::NORMAL && !e.side && !e.unknown && !e.memWr && e.wr != 0 && (e.wr & g.out[i]) == 0) { changed = true; continue; }
    o.push_back(v[i]);
  }
  if (changed) v.swap(o);
  return changed;
}


// ---- addresses: `LD HL,_buf` and friends
inline bool labelLike(const std::string& x) {              // _buf  @f  _buf+16  (no register, no number, no `$`, no memory operand)
  if (x.empty() || !(isalpha((unsigned char)x[0]) || x[0] == '_' || x[0] == '@' || x[0] == '.')) return false;
  if (regIndex(x) >= 0 || x == "BC" || x == "DE" || x == "HL" || x == "SP" || x == "IX" || x == "IY" || x == "AF") return false;
  for (char ch : x) if (!(isalnum((unsigned char)ch) || ch == '_' || ch == '@' || ch == '.' || ch == '+' || ch == '-' || ch == 'x' || ch == 'X')) return false;
  return true;
}
/** x + k for a number or a label (+ N); false when x is something else (the assembler could not follow an unknown form) */
inline bool addToAddress(const std::string& x, int k, std::string& out) {
  int n;
  if (parseNum(x, n)) { char buf[16]; snprintf(buf, sizeof buf, "0x%04X", (n + k) & 0xFFFF); out = buf; return true; }
  if (!labelLike(x)) return false;
  size_t p = x.find_last_of("+-");
  std::string base = x; int cur = 0;
  if (p != std::string::npos && p > 0) {
    int m;
    if (!parseNum(x.substr(p + 1), m)) return false;
    cur = x[p] == '-' ? -m : m; base = x.substr(0, p);
    if (base.find_first_of("+-") != std::string::npos) return false;
  } else if (x.find_first_of("+-") != std::string::npos) return false;
  const int tot = cur + k;
  out = tot == 0 ? base : base + (tot > 0 ? "+" : "-") + std::to_string(tot > 0 ? tot : -tot);
  return true;
}

// ---------------------------------------------------------------------------------------------- pass 2: known values
struct Known {
  std::string r[7];                              // A B C D E H L: token naming the value, "" = unknown
  std::map<std::string, std::string> slot;       // "(IX+3)" -> token
  int next = 1;
  int rank[7] = {0, 0, 0, 0, 0, 0, 0};           //   a copy ranks above its source: reads move to lower ranks only, so two copies of each other cannot swap forever
  int from[7] = {-1, -1, -1, -1, -1, -1, -1};    // register d was loaded from register from[d] (`LD d,s`): while both still hold the same token, a read of d can read s
  std::string fresh() { return "t" + std::to_string(next++); }
  void clearAll() { for (auto& s : r) s.clear(); slot.clear(); for (int& f : from) f = -1; for (int& x : rank) x = 0; }
  // after a CALL / RST: only what the callee may destroy is forgotten (all of it when that is not known); the frame and memory are forgotten anyway
  void afterCall(const Ins& c) {
    if (!c.clobKnown) { clearAll(); return; }
    for (int i = 0; i < 7; i++) if (c.clob & bitOf(i)) r[i].clear();
    slot.clear();
  }
  std::string tokenOf(int idx) { if (r[idx].empty()) r[idx] = fresh(); return r[idx]; }
  int holder(const std::string& tok, int except = -1) const {
    for (int i = 0; i < 7; i++) if (i != except && !tok.empty() && r[i] == tok) return i;
    return -1;
  }
};

inline std::string constToken(const std::string& imm) {
  int x;
  if (parseNum(imm, x)) return "#" + std::to_string(x & 0xFF);
  if (imm.find('$') != std::string::npos || imm.empty() || imm[0] == '(') return "";
  return "#" + imm;
}
inline const char* regName(int i) { static const char* n[] = {"A", "B", "C", "D", "E", "H", "L"}; return n[i]; }

/** what two paths agree on (equal tokens name equal values: a token is born once, on the way down the function) */
inline Known meetKnown(const Known& a, const Known& b) {
  Known m;
  m.next = std::max(a.next, b.next);
  for (int i = 0; i < 7; i++) if (a.r[i] == b.r[i]) m.r[i] = a.r[i];
  for (auto& kv : a.slot) { auto it = b.slot.find(kv.first); if (it != b.slot.end() && it->second == kv.second) m.slot[kv.first] = kv.second; }
  return m;
}

/**
 * Block-wise value tracking that also follows forward branches: a label that is only reached from earlier branches (and by falling
 * through) starts with what all of those paths agree on, so `LD (IX+0),L / LD (IX+1),H / ... JR NZ,x / ... / x: LD L,(IX+0) / LD H,(IX+1)`
 * loses the reload when HL still holds the value. A label that something later jumps back to (a loop head) or that is used as data
 * starts empty.
 */
inline bool knownValues(std::vector<Ins>& v) {
  Known k;
  std::vector<Ins> o;
  bool changed = false;
  const int n = (int)v.size();
  std::map<std::string, std::vector<int>> into;                  // label -> the branches that go there
  std::set<std::string> data;                                    // labels that are named by something that is not a branch
  std::vector<std::string> labels;
  for (int i = 0; i < n; i++) {
    if (v[i].kind == Ins::LABEL) labels.push_back(v[i].op);
    else if (v[i].kind == Ins::BRANCH) into[v[i].b].push_back(i);
  }
  for (auto& l : labels)
    for (int i = 0; i < n; i++)
      if ((v[i].kind == Ins::NORMAL && (v[i].a.find(l) != std::string::npos || v[i].b.find(l) != std::string::npos)) || (v[i].kind == Ins::RAW && v[i].op.find(l) != std::string::npos)) { data.insert(l); break; }
  std::map<int, Known> snap;                                     // state at a branch, for the label it goes to
  bool reach = true;                                             // is the next instruction reached by falling through?
  for (int i = 0; i < n; i++) {
    Ins c = v[i];
    if (c.kind == Ins::LABEL) {
      bool ok = !data.count(c.op);
      std::vector<const Known*> in;
      for (int p : into[c.op]) { auto it = snap.find(p); if (p > i || it == snap.end()) { ok = false; break; } in.push_back(&it->second); }
      Known m;
      if (ok && (reach || !in.empty())) {
        bool first = true;
        if (reach) { m = k; first = false; }
        for (const Known* s : in) { m = first ? *s : meetKnown(m, *s); first = false; }
      }
      m.next = k.next;
      k = m; reach = true; o.push_back(c); continue;
    }
    if (c.kind == Ins::BRANCH) {
      // CP n with a known A: the flags are known, the conditional jump is taken or it is not
      if (!c.a.empty() && c.op != "DJNZ" && !o.empty() && !k.r[0].empty() && k.r[0][0] == '#' && o.back().kind == Ins::NORMAL && o.back().op == "CP" && !o.back().vol && (c.a == "Z" || c.a == "NZ" || c.a == "C" || c.a == "NC")) {
        int imm, av;
        if (parseNum(o.back().a, imm) && parseNum(k.r[0].substr(1), av)) {
          imm &= 255; av &= 255;
          const bool z = av == imm, cy = av < imm;
          const bool taken = c.a == "Z" ? z : c.a == "NZ" ? !z : c.a == "C" ? cy : !cy;
          changed = true;
          if (!taken) continue;
          c.a.clear();
        }
      }
      if (c.op == "DJNZ") k.r[1].clear();
      snap[i] = k;
      o.push_back(c);
      if (c.a.empty() && c.op != "DJNZ") { k.clearAll(); reach = false; }
      continue;
    }
    if (c.kind == Ins::RAW) { k.clearAll(); o.push_back(c); continue; }
    if (c.op == "RET" || c.op == "JP") {
      o.push_back(c);
      if (c.op == "RET" && !c.a.empty()) continue;               // RET cc: the state goes on
      k.clearAll();
      if ((c.op == "RET" && c.a.empty()) || (c.op == "JP" && c.b.empty())) reach = false;
      continue;
    }

    // copy propagation: a register that was loaded from another one (`LD E,C`) is read as that one while both still hold the same value;
    // the copy then often has no reader left and the dead instruction pass removes it
    if (!c.vol) {
      auto origin = [&](std::string& opd) {
        Opd x = parseOpd(opd);
        if (x.k != Opd::R8) return;
        const int q = k.from[x.r8];
        if (q >= 0 && q != x.r8 && k.rank[q] < k.rank[x.r8] && !k.r[x.r8].empty() && k.r[q] == k.r[x.r8]) { opd = regName(q); changed = true; }
      };
      const std::string& o2 = c.op;
      if (o2 == "LD") { Opd d0 = parseOpd(c.a); if (d0.k == Opd::R8 || (d0.k == Opd::IND && c.a == "(HL)") || d0.k == Opd::IDX) origin(c.b); }          // LD (BC),r / LD (DE),r only exist for A
      else if ((o2 == "ADD" || o2 == "ADC" || o2 == "SBC") && c.a == "A") origin(c.b);
      else if (o2 == "SUB" || o2 == "AND" || o2 == "OR" || o2 == "XOR" || o2 == "CP") origin(c.a);
    }

    Eff e = effects(c);
    Opd a = parseOpd(c.a), b = parseOpd(c.b);

    if (c.vol) {                                                     // a volatile access: nothing is known about it, nothing is learnt from it
      for (int r = 0; r < 7; r++) if (e.wr & bitOf(r)) k.r[r].clear();
      if (e.unknown) k.clearAll();
      else if (c.op == "CALL" || c.op == "RST") k.afterCall(c);
      else if (isIndexed(a)) k.slot.erase(c.a);
      else if (isIndexed(b)) k.slot.erase(c.b);
      else if (e.memWr && a.k != Opd::MEM && b.k != Opd::MEM) k.slot.clear();
      o.push_back(c); continue;
    }

    // LD A,(_x) / LD (_x),A while a register pair holds the address _x:  LD A,(HL) 7 T-states, 1 byte instead of 13, 3  (BC / DE only have the A forms)
    if (c.op == "LD" && ((a.k == Opd::R8 && a.r8 == 0 && b.k == Opd::MEM) || (b.k == Opd::R8 && b.r8 == 0 && a.k == Opd::MEM))) {
      const bool load = a.k == Opd::R8;
      const std::string& m = load ? c.b : c.a;
      const std::string x = m.substr(1, m.size() - 2);
      if (labelLike(x)) {
        static const struct { int hi; const char* ind; } pr[3] = {{5, "(HL)"}, {3, "(DE)"}, {1, "(BC)"}};
        for (auto& q : pr) {
          if (k.r[q.hi] != ">" + x || k.r[q.hi + 1] != "<" + x) continue;
          (load ? c.b : c.a) = q.ind;
          changed = true;
          if (load) k.r[0].clear();
          o.push_back(c); goto next_ins;
        }
      }
    }

    if (c.op == "LD" && a.k == Opd::R8) {
      int d = a.r8;
      if (b.k == Opd::R8) {                                           // LD r,s
        int s = b.r8;
        if (!k.r[d].empty() && k.r[d] == k.r[s]) { changed = true; continue; }
        std::string t = k.tokenOf(s);
        k.r[d] = t; k.from[d] = s; k.rank[d] = k.rank[s] + 1; o.push_back(c); continue;
      }
      if (b.k == Opd::IMM) {                                          // LD r,n
        std::string t = constToken(c.b);
        if (!t.empty()) {
          if (k.r[d] == t) { changed = true; continue; }
          int q = k.holder(t, d);
          if (q >= 0) { c.b = regName(q); changed = true; }
          k.r[d] = t;
        } else k.r[d].clear();
        o.push_back(c); continue;
      }
      if (b.k == Opd::IDX) {                                          // LD r,(IX+d)
        auto it = k.slot.find(c.b);
        if (it != k.slot.end()) {
          const std::string t = it->second;
          int q = k.holder(t, -1);
          if (k.r[d] == t) { changed = true; continue; }
          if (q >= 0) { c.b = regName(q); changed = true; }
          else if (t[0] == '#') { c.b = t.substr(1); changed = true; }
          k.r[d] = t; o.push_back(c); continue;
        }
        std::string t = k.fresh();
        k.slot[c.b] = t; k.r[d] = t; o.push_back(c); continue;
      }
      k.r[d].clear(); o.push_back(c); continue;                       // LD r,(HL) / (nn) ...
    }
    if (c.op == "LD" && a.k == Opd::IDX) {                            // LD (IX+d),r / n
      if (b.k == Opd::R8) {
        std::string t = k.tokenOf(b.r8);
        auto it = k.slot.find(c.a);
        if (it != k.slot.end() && it->second == t) { changed = true; continue; }
        k.slot[c.a] = t; o.push_back(c); continue;
      }
      if (b.k == Opd::IMM) {
        std::string t = constToken(c.b);
        auto it = k.slot.find(c.a);
        if (!t.empty() && it != k.slot.end() && it->second == t) { changed = true; continue; }
        if (t.empty()) k.slot.erase(c.a); else k.slot[c.a] = t;
        o.push_back(c); continue;
      }
      k.slot.erase(c.a); o.push_back(c); continue;
    }
    if (c.op == "LD" && (a.k == Opd::R16) && b.k == Opd::IMM) {          // LD rr,nn
      int x;
      int hi = a.regs == (rH | rL) ? 5 : a.regs == (rD | rE) ? 3 : a.regs == (rB | rC) ? 1 : -1;
      if (hi >= 0 && parseNum(c.b, x)) { k.r[hi] = "#" + std::to_string((x >> 8) & 0xFF); k.r[hi + 1] = "#" + std::to_string(x & 0xFF); }
      else if (hi >= 0 && labelLike(c.b)) {                                // LD HL,_x: the register pair holds an address; the same load again is redundant
        if (k.r[hi] == ">" + c.b && k.r[hi + 1] == "<" + c.b) { changed = true; continue; }
        k.r[hi] = ">" + c.b; k.r[hi + 1] = "<" + c.b;
      }
      else if (hi >= 0) { k.r[hi].clear(); k.r[hi + 1].clear(); }
      o.push_back(c); continue;
    }
    if (c.op == "EX" && c.a == "DE" && c.b == "HL") { std::swap(k.r[3], k.r[5]); std::swap(k.r[4], k.r[6]); o.push_back(c); continue; }
    // everything else: forget what it writes
    if (e.unknown) { k.clearAll(); o.push_back(c); continue; }
    if (c.op == "CALL" || c.op == "RST") { k.afterCall(c); o.push_back(c); continue; }
    for (int r = 0; r < 7; r++) if (e.wr & bitOf(r)) k.r[r].clear();
    if (e.memWr) {
      if (isIndexed(a)) k.slot.erase(c.a);
      else if (isIndexed(b)) k.slot.erase(c.b);
      else if (a.k == Opd::MEM || b.k == Opd::MEM) {}                       // a global, never a frame slot
      else k.slot.clear();                                                   // through a pointer
    }
    o.push_back(c);
    next_ins:;
  }
  if (changed) v.swap(o);
  return changed;
}

// ---------------------------------------------------------------------------------------------- pass 3: rewrites that need liveness
inline bool numIs(const std::string& s, int v) { int x; return parseNum(s, x) && x == v; }

inline bool rewrites(std::vector<Ins>& v, M retLive, int level, int fnLevel) {
  Graph g;
  liveness(v, retLive, g);
  const int n = (int)v.size();
  for (int i = 0; i < n; i++) {
    Ins& c = v[i];
    if (c.kind != Ins::NORMAL) continue;
    if (c.vol || (i + 1 < n && v[i + 1].vol) || (i + 2 < n && v[i + 2].vol) || (i + 3 < n && v[i + 3].vol)) continue;     // volatile accesses are left exactly as written
    const M live = g.out[i];
    const bool hasNext = i + 1 < n && v[i + 1].kind == Ins::NORMAL;

    // LD L,n ; LD H,m  (either order, also D/E and B/C)  ->  LD HL,nm: 3 bytes instead of 4, no flags involved
    if (c.op == "LD" && hasNext && v[i + 1].op == "LD") {
      static const char* pr[3][3] = {{"H", "L", "HL"}, {"D", "E", "DE"}, {"B", "C", "BC"}};
      int x, y;
      for (auto& q : pr) {
        const Ins& d = v[i + 1];
        bool hl = c.a == q[0] && d.a == q[1], lh = c.a == q[1] && d.a == q[0];
        if (!(hl || lh) || !parseNum(c.b, x) || !parseNum(d.b, y) || c.b.empty() || d.b.empty()) continue;
        if (parseOpd(c.b).k != Opd::IMM || parseOpd(d.b).k != Opd::IMM) continue;
        int hi = hl ? x : y, lo = hl ? y : x;
        char buf[16]; snprintf(buf, sizeof buf, "0x%04X", ((hi & 0xFF) << 8) | (lo & 0xFF));
        v[i] = mk("LD", q[2], buf, c.cmt.empty() ? d.cmt : c.cmt); v.erase(v.begin() + i + 1); return true;
      }
    }
    // LD HL,_buf ; LD DE,16 ; ADD HL,DE  ->  LD HL,_buf+16 ; LD DE,16: the assembler adds, the CPU does not (also for numbers)
    if (c.op == "LD" && c.a == "HL" && i + 2 < n && v[i + 1].kind == Ins::NORMAL && v[i + 1].op == "LD" && v[i + 1].a == "DE" && v[i + 2].kind == Ins::NORMAL &&
        v[i + 2].op == "ADD" && v[i + 2].a == "HL" && v[i + 2].b == "DE" && !(g.out[i + 2] & fC) && !(g.out[i + 2] & fH) && !v[i + 1].vol && !v[i + 2].vol) {
      int k;
      std::string folded;
      // (`LD DE,16` stays: DE holds 16 afterwards, the dead instruction pass drops it when nothing reads it)
      if (parseNum(v[i + 1].b, k) && addToAddress(c.b, k, folded)) { v[i] = mk("LD", "HL", folded, c.cmt); v.erase(v.begin() + i + 2); return true; }
    }
    // LD HL,_buf ; LD DE,16 ; ADD HL,DE ; EX DE,HL  ->  LD DE,_buf+16 ; LD HL,16  (the HL load goes away when HL is dead: the usual `buf + 16` as the second operand)
    if (c.op == "LD" && c.a == "HL" && i + 3 < n && v[i + 1].kind == Ins::NORMAL && v[i + 1].op == "LD" && v[i + 1].a == "DE" && v[i + 2].kind == Ins::NORMAL &&
        v[i + 2].op == "ADD" && v[i + 2].a == "HL" && v[i + 2].b == "DE" && v[i + 3].kind == Ins::NORMAL && v[i + 3].op == "EX" && v[i + 3].a == "DE" && v[i + 3].b == "HL" &&
        !(g.out[i + 3] & (fC | fH)) && !v[i + 1].vol && !v[i + 2].vol && !v[i + 3].vol) {
      int k;
      std::string folded;
      if (parseNum(v[i + 1].b, k) && addToAddress(c.b, k, folded)) {
        Ins d = mk("LD", "DE", folded, c.cmt), h = mk("LD", "HL", v[i + 1].b);
        v.erase(v.begin() + i, v.begin() + i + 4);
        v.insert(v.begin() + i, {d, h});
        return true;
      }
    }
    // LD HL,_buf ; INC HL / DEC HL  ->  LD HL,_buf+1 (the same for DE, BC): the assembler adds. INC / DEC of a pair leave the flags alone
    if (c.op == "LD" && (c.a == "HL" || c.a == "DE" || c.a == "BC") && i + 1 < n && v[i + 1].kind == Ins::NORMAL && (v[i + 1].op == "INC" || v[i + 1].op == "DEC") && v[i + 1].a == c.a && !v[i + 1].vol) {
      std::string folded;
      if (addToAddress(c.b, v[i + 1].op == "INC" ? 1 : -1, folded)) { v[i] = mk("LD", c.a.c_str(), folded, c.cmt); v.erase(v.begin() + i + 1); return true; }
    }
    // PUSH HL ; POP DE  ->  LD D,H ; LD E,L   (8 T-states instead of 21, the same two bytes; the same for the other pairs, not AF)
    if (c.op == "PUSH" && hasNext && v[i + 1].op == "POP" && c.a != v[i + 1].a && !v[i + 1].vol) {
      static const char* lo[3][3] = {{"HL", "H", "L"}, {"DE", "D", "E"}, {"BC", "B", "C"}};
      const char *sh = nullptr, *sl = nullptr, *dh = nullptr, *dl = nullptr;
      for (auto& q : lo) { if (c.a == q[0]) { sh = q[1]; sl = q[2]; } if (v[i + 1].a == q[0]) { dh = q[1]; dl = q[2]; } }
      if (sh && dh) {
        Ins x = mk("LD", dh, sh, c.cmt), y = mk("LD", dl, sl, v[i + 1].cmt);
        v.erase(v.begin() + i, v.begin() + i + 2);
        v.insert(v.begin() + i, {x, y});
        return true;
      }
    }
    // a 16 bit value in BC (see frames()):  LD E,C ; LD D,B ; [OR A ;] ADD/ADC/SBC HL,DE  (DE dead)  ->  [OR A ;] ADD/ADC/SBC HL,BC
    if (c.op == "LD" && c.a == "E" && c.b == "C" && i + 3 < n && v[i + 1].kind == Ins::NORMAL && v[i + 1].op == "LD" && v[i + 1].a == "D" && v[i + 1].b == "B") {
      int j = i + 2;
      bool orA = v[j].kind == Ins::NORMAL && v[j].op == "OR" && v[j].a == "A";
      int k = orA ? j + 1 : j;
      if (k < n && v[k].kind == Ins::NORMAL && v[k].a == "HL" && v[k].b == "DE" && (v[k].op == "ADD" || v[k].op == "ADC" || v[k].op == "SBC") && !(g.out[k] & (rD | rE)) && !v[k].vol) {
        v[k].b = "BC";
        v.erase(v.begin() + i, v.begin() + i + 2);
        return true;
      }
    }
    // LD L,C ; LD H,B ; INC/DEC HL ; LD C,L ; LD B,H  (HL dead)  ->  INC/DEC BC
    if (c.op == "LD" && c.a == "L" && c.b == "C" && i + 4 < n && v[i + 1].op == "LD" && v[i + 1].a == "H" && v[i + 1].b == "B" && (v[i + 2].op == "INC" || v[i + 2].op == "DEC") &&
        v[i + 2].a == "HL" && v[i + 3].op == "LD" && v[i + 3].a == "C" && v[i + 3].b == "L" && v[i + 4].op == "LD" && v[i + 4].a == "B" && v[i + 4].b == "H" && !(g.out[i + 4] & (rH | rL))) {
      bool ok = true;
      for (int t = 1; t <= 4; t++) if (v[i + t].kind != Ins::NORMAL || v[i + t].vol) ok = false;
      if (ok) { v[i] = mk(v[i + 2].op.c_str(), "BC", "", c.cmt); v.erase(v.begin() + i + 1, v.begin() + i + 5); return true; }
    }
    // LD DE,x ; LD L,E ; LD H,D  (DE dead afterwards)  ->  LD HL,x      (the same for BC)
    if (c.op == "LD" && c.kind == Ins::NORMAL && !c.vol && (c.a == "DE" || c.a == "BC") && !InsUtil::isReg16(c.b) && i + 2 < n && isOp(v[i + 1], "LD") && isOp(v[i + 2], "LD") && !v[i + 1].vol && !v[i + 2].vol &&
        ((v[i + 1].a == "L" && v[i + 1].b == (c.a == "DE" ? "E" : "C") && v[i + 2].a == "H" && v[i + 2].b == (c.a == "DE" ? "D" : "B")) || (v[i + 1].a == "H" && v[i + 1].b == (c.a == "DE" ? "D" : "B") && v[i + 2].a == "L" && v[i + 2].b == (c.a == "DE" ? "E" : "C"))) &&
        !(g.out[i + 2] & (c.a == "DE" ? (rD | rE) : (rB | rC)))) {
      const std::string cm = c.cmt, x = c.b;
      v[i] = mk("LD", "HL", x, cm);
      v.erase(v.begin() + i + 1, v.begin() + i + 3);
      return true;
    }
    // LD DE,x ; ... ; LD L,E ; LD H,D  (DE dead afterwards, `...` does not touch DE / HL)  ->  LD HL,x ; ...
    if (c.op == "LD" && c.kind == Ins::NORMAL && !c.vol && i + 1 < n && ((c.a == "L" && (c.b == "E" || c.b == "C")) || (c.a == "H" && (c.b == "D" || c.b == "B"))) && isOp(v[i + 1], "LD") && !v[i + 1].vol) {
      const bool lowFirst = c.a == "L";
      const std::string lo = lowFirst ? c.b : v[i + 1].b, hi = lowFirst ? v[i + 1].b : c.b;
      if (v[i + 1].a == (lowFirst ? "H" : "L") && ((lo == "E" && hi == "D") || (lo == "C" && hi == "B"))) {
        const std::string PP = lo == "E" ? "DE" : "BC";
        const M pm = lo == "E" ? (rD | rE) : (rB | rC);
        if (!(g.out[i + 1] & pm)) {
          int j = i - 1;
          bool hit = false;
          for (int steps = 0; j >= 0 && steps < 8; steps++, j--) {
            const Ins& u = v[j];
            if (u.kind != Ins::NORMAL || u.vol) break;
            if (u.op == "LD" && u.a == PP && !InsUtil::isReg16(u.b)) { hit = true; break; }
            const Eff e2 = effects(u);
            if (e2.unknown || ((e2.rd | e2.wr) & (pm | rH | rL))) break;
          }
          if (hit) {
            v[j] = mk("LD", "HL", v[j].b, v[j].cmt);
            v.erase(v.begin() + i, v.begin() + i + 2);
            return true;
          }
        }
      }
    }
    // a postfix `n--` / `n++` of a pair variable: the old value in HL, the new one in the pair
    //   LD L,C ; LD H,B ; DEC HL ; LD C,L ; LD B,H ; INC HL   ->   LD L,C ; LD H,B ; DEC BC            (the same for INC / DEC swapped and for DE)
    //   LD L,C ; LD H,B ; INC/DEC BC ; LD A,H ; OR L  (HL dead)  ->   LD A,B ; OR C ; INC/DEC BC       (the pair steps without touching the flags of the test)
    if (c.op == "LD" && c.kind == Ins::NORMAL && !c.vol && i + 5 < n && ((c.a == "L" && c.b == "C") || (c.a == "L" && c.b == "E")) && isOp(v[i + 1], "LD") && v[i + 1].a == "H" && v[i + 1].b == (c.b == "C" ? "B" : "D") &&
        (isOp(v[i + 2], "INC") || isOp(v[i + 2], "DEC")) && v[i + 2].a == "HL" && isOp(v[i + 3], "LD") && v[i + 3].a == c.b && v[i + 3].b == "L" && isOp(v[i + 4], "LD") && v[i + 4].a == v[i + 1].b && v[i + 4].b == "H" &&
        isOp(v[i + 5], v[i + 2].op == "INC" ? "DEC" : "INC") && v[i + 5].a == "HL") {
      bool ok = true;
      for (int t = 1; t <= 5; t++) if (v[i + t].kind != Ins::NORMAL || v[i + t].vol) ok = false;
      if (ok) {
        const std::string P = c.b == "C" ? "BC" : "DE";
        const Ins step = mk(v[i + 2].op.c_str(), P, "", v[i + 2].cmt);
        v[i + 2] = step;
        v.erase(v.begin() + i + 3, v.begin() + i + 6);
        return true;
      }
    }
    if (c.op == "LD" && c.kind == Ins::NORMAL && !c.vol && i + 4 < n && ((c.a == "L" && c.b == "C") || (c.a == "L" && c.b == "E")) && isOp(v[i + 1], "LD") && v[i + 1].a == "H" && v[i + 1].b == (c.b == "C" ? "B" : "D") &&
        (isOp(v[i + 2], "INC") || isOp(v[i + 2], "DEC")) && v[i + 2].a == (c.b == "C" ? "BC" : "DE") && isOp(v[i + 3], "LD") && v[i + 3].a == "A" && v[i + 3].b == "H" && isOp(v[i + 4], "OR") && v[i + 4].a == "L" &&
        !(g.out[i + 4] & (rH | rL))) {
      bool ok = true;
      for (int t = 1; t <= 4; t++) if (v[i + t].kind != Ins::NORMAL || v[i + t].vol) ok = false;
      if (ok) {
        const Ins step = v[i + 2];
        const std::string lo = c.b, hi = v[i + 1].b, cm = c.cmt, cm2 = v[i + 4].cmt;      // (c is v[i])
        v[i] = mk("LD", "A", hi, cm);
        v[i + 1] = mk("OR", lo, "", cm2);
        v[i + 2] = step;
        v.erase(v.begin() + i + 3, v.begin() + i + 5);
        return true;
      }
    }
    // 16 bit unsigned compare with a constant, when only the carry is used afterwards (and HL, DE, A and the other flags are dead):
    //   [LD L,C ; LD H,B ;] LD DE,K ; OR A ; SBC HL,DE   ->   LD A,C ; SUB K&255 ; LD A,B ; SBC A,K>>8        (x < K;  22 T-states instead of 37)
    //   LD HL,K ; OR A ; SBC HL,BC (DE)                   ->   LD A,K&255 ; SUB C ; LD A,K>>8 ; SBC A,B      (x > K;  22 instead of 29)
    // The result is the same: the carry out of the 16 bit subtraction is the borrow of its high byte. The zero flag is not (that of a 16 bit result),
    // so a following JR Z / JR NZ keeps the original sequence.
    bool cmpOk = false;
    if (c.op == "LD" && c.kind == Ins::NORMAL && !c.vol && i + 2 < n && isOp(v[i + 1], "OR") && v[i + 1].a == "A" && isOp(v[i + 2], "SBC") && v[i + 2].a == "HL" && !v[i + 1].vol && !v[i + 2].vol &&
        !(g.out[i + 2] & (rH | rL | (c.a == "DE" ? (rD | rE) : (M)0) | fZ | fS | fP | fH))) {            // (DE is the constant's register in the first form, the variable in the second)
      cmpOk = !(g.out[i + 2] & rA);
      if (!cmpOk) {
        // `OR A` only clears the carry, but it reads A, so a loop around the compare keeps A "live": look again with the OR A made a plain write
        std::vector<Ins> t = v;
        t[i + 1] = mk("XOR", "A");
        Graph g2;
        liveness(t, retLive, g2);
        cmpOk = !(g2.out[i + 2] & rA);
      }
    }
    if (cmpOk) {
      int K;
      if (c.a == "DE" && v[i + 2].b == "DE" && parseNum(c.b, K)) {
        K &= 0xFFFF;
        std::string lo = "L", hi = "H";
        int from = i;
        if (i >= 2 && isOp(v[i - 1], "LD") && isOp(v[i - 2], "LD") && !v[i - 1].vol && !v[i - 2].vol) {         // the value was copied into HL just for this
          const Ins &x = v[i - 2], &y = v[i - 1];
          if (x.a == "L" && y.a == "H" && ((x.b == "C" && y.b == "B") || (x.b == "E" && y.b == "D"))) { lo = x.b; hi = y.b; from = i - 2; }
        }
        std::vector<Ins> r;
        if ((K & 255) == 0) { r.push_back(mk("LD", "A", hi)); r.push_back(mk("SUB", std::to_string(K >> 8))); }
        else { r.push_back(mk("LD", "A", lo)); r.push_back(mk("SUB", std::to_string(K & 255))); r.push_back(mk("LD", "A", hi)); r.push_back(mk("SBC", "A", std::to_string(K >> 8))); }
        v.erase(v.begin() + from, v.begin() + i + 3);
        v.insert(v.begin() + from, r.begin(), r.end());
        return true;
      }
      if (c.a == "HL" && (v[i + 2].b == "BC" || v[i + 2].b == "DE") && parseNum(c.b, K)) {
        K &= 0xFFFF;
        const std::string lo = v[i + 2].b == "BC" ? "C" : "E", hi = v[i + 2].b == "BC" ? "B" : "D";
        // 0 < x is x != 0:  LD HL,0 ; OR A ; SBC HL,rr ; JR C / NC  ->  LD A,hi ; OR lo ; JR NZ / Z       (8 T-states instead of 29; nothing reads the carry afterwards)
        if (K == 0 && i + 3 < n && v[i + 3].kind == Ins::BRANCH && (v[i + 3].a == "C" || v[i + 3].a == "NC") && !(g.out[i + 3] & (fC | fZ | fS | fP | fH))) {
          const std::string cm = c.cmt;
          v[i + 3].a = v[i + 3].a == "C" ? "NZ" : "Z";
          v[i] = mk("LD", "A", hi, cm);
          v[i + 1] = mk("OR", lo);
          v.erase(v.begin() + i + 2);
          return true;
        }
        std::vector<Ins> r;
        r.push_back(mk("LD", "A", std::to_string(K & 255))); r.push_back(mk("SUB", lo)); r.push_back(mk("LD", "A", std::to_string(K >> 8))); r.push_back(mk("SBC", "A", hi));   // (K < x needs the low bytes even when K's is 0)
        v.erase(v.begin() + i, v.begin() + i + 3);
        v.insert(v.begin() + i, r.begin(), r.end());
        return true;
      }
    }
    // 16 bit equality with a constant, the result only used by the jump (HL, DE, A and the flags dead on both paths):
    //   [LD L,C ; LD H,B ;] LD DE,K ; OR A ; SBC HL,DE ; JR NZ,T   ->   LD A,C ; CP K&255 ; JR NZ,T ; LD A,B ; CP K>>8 ; JR NZ,T      (23 T-states when the low bytes differ, instead of 34)
    //   the same with JR Z,T:  ... ; JR NZ,S ; LD A,B ; CP K>>8 ; JR Z,T ; S:
    if (c.op == "LD" && c.a == "DE" && c.kind == Ins::NORMAL && !c.vol && i + 3 < n && isOp(v[i + 1], "OR") && v[i + 1].a == "A" && isOp(v[i + 2], "SBC") && v[i + 2].a == "HL" && v[i + 2].b == "DE" &&
        v[i + 3].kind == Ins::BRANCH && (v[i + 3].a == "NZ" || v[i + 3].a == "Z") && !v[i + 1].vol && !v[i + 2].vol) {
      int K;
      const bool wantNZ = v[i + 3].a == "NZ";
      M after = g.out[i + 3];                        // live on the path that falls through and (through the union) on the jump
      {
        // `OR A` reads A, so a loop around the compare keeps A "live": look again with the OR A made a plain write
        std::vector<Ins> t = v;
        t[i + 1] = mk("XOR", "A");
        Graph g2;
        liveness(t, retLive, g2);
        after = g2.out[i + 3];
      }
      if (parseNum(c.b, K) && !(after & (rH | rL | rD | rE | rA | fC | fZ | fS | fP | fH))) {
        K &= 0xFFFF;
        std::string lo = "L", hi = "H";
        int from = i;
        if (i >= 2 && isOp(v[i - 1], "LD") && isOp(v[i - 2], "LD") && !v[i - 1].vol && !v[i - 2].vol) {
          const Ins &x = v[i - 2], &y = v[i - 1];
          if (x.a == "L" && y.a == "H" && ((x.b == "C" && y.b == "B") || (x.b == "E" && y.b == "D"))) { lo = x.b; hi = y.b; from = i - 2; }
        }
        const Ins jmp = v[i + 3];
        auto test = [&](const std::string& r, int k) { std::vector<Ins> t; t.push_back(mk("LD", "A", r)); if (k == 0) t.push_back(mk("OR", "A")); else t.push_back(mk("CP", std::to_string(k))); return t; };
        std::vector<Ins> r = test(lo, K & 255), h = test(hi, K >> 8);
        Ins j1 = jmp, j2 = jmp;
        j1.a = "NZ"; j2.a = wantNZ ? "NZ" : "Z";
        std::string skip;
        if (!wantNZ) {
          std::set<std::string> names;
          for (auto& u : v) if (u.kind == Ins::LABEL) names.insert(u.op);
          skip = jmp.b + "ne";
          while (names.count(skip)) skip += "e";
          j1.b = skip;
        }
        std::vector<Ins> out(r);
        out.push_back(j1);
        out.insert(out.end(), h.begin(), h.end());
        out.push_back(j2);
        if (!wantNZ) { Ins lb; lb.kind = Ins::LABEL; lb.op = skip; lb.lvl = jmp.lvl; out.push_back(lb); }
        v.erase(v.begin() + from, v.begin() + i + 4);
        v.insert(v.begin() + from, out.begin(), out.end());
        return true;
      }
    }
    // a pointer in DE / BC stepped by a small constant through HL:  LD L,E ; LD H,D ; LD DE,k ; ADD HL,DE ; LD E,L ; LD D,H  (HL dead)  ->  INC DE  x k   (k <= 6)
    if (c.op == "LD" && c.a == "L" && i + 5 < n && (c.b == "E" || c.b == "C")) {
      const bool de = c.b == "E";
      const std::string P = de ? "DE" : "BC", hi = de ? "D" : "B";
      int k;
      if (isOp(v[i + 1], "LD") && v[i + 1].a == "H" && v[i + 1].b == hi && isOp(v[i + 2], "LD") && v[i + 2].a == P && parseNum(v[i + 2].b, k) && k >= 1 && k <= 6 &&
          isOp(v[i + 3], "ADD") && v[i + 3].a == "HL" && v[i + 3].b == P && isOp(v[i + 4], "LD") && v[i + 4].a == c.b && v[i + 4].b == "L" && isOp(v[i + 5], "LD") && v[i + 5].a == hi && v[i + 5].b == "H" &&
          !(g.out[i + 5] & (rH | rL | fC | fH)) ) {
        bool vol = false;
        for (int t = 0; t < 6; t++) if (v[i + t].vol) vol = true;
        if (!vol) {
          std::vector<Ins> r;
          for (int t = 0; t < k; t++) r.push_back(mk("INC", P));
          v.erase(v.begin() + i, v.begin() + i + 6);
          v.insert(v.begin() + i, r.begin(), r.end());
          return true;
        }
      }
    }
    // two neighbouring bytes combined, the second read first into a temporary (the operations are commutative):
    //   INC HL ; LD r,(HL) ; DEC HL ; LD A,(HL) ; OP A,r      ->   LD A,(HL) ; INC HL ; OP A,(HL) ; (a following INC HL is now done, else DEC HL)
    //   (and the same walking downwards)    OP = ADD ADC AND OR XOR, r dead afterwards: the temporary and 8 T-states go, the flags are those of the same operation
    if ((isOp(c, "INC") || isOp(c, "DEC")) && c.a == "HL" && i + 4 < n && isOp(v[i + 1], "LD") && v[i + 1].b == "(HL)" && (v[i + 1].a == "B" || v[i + 1].a == "C" || v[i + 1].a == "D" || v[i + 1].a == "E") &&
        isOp(v[i + 2], c.op == "INC" ? "DEC" : "INC") && v[i + 2].a == "HL" && isOp(v[i + 3], "LD") && v[i + 3].a == "A" && v[i + 3].b == "(HL)" &&
        (isOp(v[i + 4], "ADD") || isOp(v[i + 4], "ADC") || isOp(v[i + 4], "AND") || isOp(v[i + 4], "OR") || isOp(v[i + 4], "XOR")) && v[i + 4].kind == Ins::NORMAL) {
      const Ins& o = v[i + 4];
      const std::string r = v[i + 1].a;
      const bool two = o.op == "ADD" || o.op == "ADC";
      const M mr = r == "B" ? rB : r == "C" ? rC : r == "D" ? rD : rE;
      bool vol = false;
      for (int t = 0; t < 5; t++) if (v[i + t].vol) vol = true;
      if (!vol && (two ? (o.a == "A" && o.b == r) : o.a == r) && !(g.out[i + 4] & mr)) {
        const std::string cm = c.cmt;
        std::vector<Ins> r2;
        r2.push_back(mk("LD", "A", "(HL)"));
        r2.push_back(mk(c.op.c_str(), "HL"));
        if (two) r2.push_back(mk(o.op.c_str(), "A", "(HL)")); else r2.push_back(mk(o.op.c_str(), "(HL)"));
        const bool absorb = i + 5 < n && isOp(v[i + 5], c.op.c_str()) && v[i + 5].a == "HL" && !v[i + 5].vol;
        if (!absorb) r2.push_back(mk(c.op == "INC" ? "DEC" : "INC", "HL"));
        v.erase(v.begin() + i, v.begin() + i + (absorb ? 6 : 5));
        v.insert(v.begin() + i, r2.begin(), r2.end());
        v[i].cmt = cm;
        return true;
      }
    }
    // PUSH AF ; (instructions that leave A and the flags alone) ; POP AF   ->  the instructions
    if (c.op == "PUSH" && c.a == "AF") {
      int j = i + 1;
      bool ok = true;
      while (j < n && j <= i + 3 && !isOp(v[j], "POP")) {
        const Ins& u = v[j];
        if (u.kind != Ins::NORMAL || u.vol || u.op == "CALL" || u.op == "RST" || u.op == "JP" || u.op == "RET" || u.op == "PUSH" || u.op == "EX" || u.op == "EXX" || u.op == "HALT" ||
            u.a.find("SP") != std::string::npos || u.b.find("SP") != std::string::npos) { ok = false; break; }
        Eff e2 = effects(u);
        if (e2.unknown || (e2.wr & (rA | FLG))) { ok = false; break; }
        j++;
      }
      if (ok && j < n && j > i + 1 && isOp(v[j], "POP") && v[j].a == "AF" && !v[j].vol) { v.erase(v.begin() + j); v.erase(v.begin() + i); return true; }
    }
    // LD A,(HL) ; INC/DEC A ; LD (HL),A   (A dead afterwards)  ->  INC/DEC (HL)
    if (c.op == "LD" && c.a == "A" && c.b == "(HL)" && i + 2 < n && (isOp(v[i + 1], "INC") || isOp(v[i + 1], "DEC")) && v[i + 1].a == "A" && isOp(v[i + 2], "LD") && v[i + 2].a == "(HL)" && v[i + 2].b == "A" &&
        !(g.out[i + 2] & rA) && !v[i + 1].vol && !v[i + 2].vol) {
      v[i] = mk(v[i + 1].op.c_str(), "(HL)", "", c.cmt);
      v.erase(v.begin() + i + 1, v.begin() + i + 3);
      return true;
    }
    // PUSH HL ; LD L,E ; LD H,D ; POP DE  ->  EX DE,HL      (HL and DE swap places; the same the other way round)
    if (c.op == "PUSH" && c.kind == Ins::NORMAL && i + 3 < n && !c.vol) {
      const bool a = c.a == "HL" && isOp(v[i + 1], "LD") && v[i + 1].a == "L" && v[i + 1].b == "E" && isOp(v[i + 2], "LD") && v[i + 2].a == "H" && v[i + 2].b == "D" && isOp(v[i + 3], "POP") && v[i + 3].a == "DE";
      const bool b = c.a == "DE" && isOp(v[i + 1], "LD") && v[i + 1].a == "E" && v[i + 1].b == "L" && isOp(v[i + 2], "LD") && v[i + 2].a == "D" && v[i + 2].b == "H" && isOp(v[i + 3], "POP") && v[i + 3].a == "HL";
      if ((a || b) && !v[i + 1].vol && !v[i + 2].vol && !v[i + 3].vol) { v[i] = mk("EX", "DE", "HL", c.cmt); v.erase(v.begin() + i + 1, v.begin() + i + 4); return true; }
    }
    // LD HL,x ; LD E,L ; LD D,H  (HL dead)  ->  LD DE,x      (the same for BC)
    if (c.op == "LD" && c.a == "HL" && c.kind == Ins::NORMAL && i + 2 < n && !c.vol && isOp(v[i + 1], "LD") && isOp(v[i + 2], "LD") && !v[i + 1].vol && !v[i + 2].vol && !(g.out[i + 2] & (rH | rL))) {
      Opd x = parseOpd(c.b);
      if (x.k == Opd::IMM || x.k == Opd::MEM) {
        const char* pr = nullptr;
        if (v[i + 1].a == "E" && v[i + 1].b == "L" && v[i + 2].a == "D" && v[i + 2].b == "H") pr = "DE";
        if (v[i + 1].a == "C" && v[i + 1].b == "L" && v[i + 2].a == "B" && v[i + 2].b == "H") pr = "BC";
        if (pr) { v[i] = mk("LD", pr, c.b, c.cmt); v.erase(v.begin() + i + 1, v.begin() + i + 3); return true; }
      }
    }
    // a pointer kept in BC / DE: the copy in HL is only there to reach memory
    //   LD L,E ; LD H,D ; ... ; INC/DEC HL ; LD E,L ; LD D,H   (HL dead)  ->  the same without the copy back:  ... ; INC/DEC DE     (the `...` leave L, H, E, D alone)
    if ((c.op == "INC" || c.op == "DEC") && c.a == "HL" && c.kind == Ins::NORMAL && i + 2 < n && !(g.out[i + 2] & (rH | rL)) && !c.vol) {
      static const char* pr[2][3] = {{"BC", "C", "B"}, {"DE", "E", "D"}};
      for (auto& q : pr) {
        if (!(isOp(v[i + 1], "LD") && v[i + 1].a == q[1] && v[i + 1].b == "L" && isOp(v[i + 2], "LD") && v[i + 2].a == q[2] && v[i + 2].b == "H") || v[i + 1].vol || v[i + 2].vol) continue;
        const M pm = (q[0][0] == 'B') ? (rB | rC) : (rD | rE);
        int j = i - 1;
        bool ok = false;
        for (int steps = 0; j > 0 && steps < 12; steps++, j--) {
          const Ins& u = v[j];
          if ((u.kind == Ins::BRANCH && !u.a.empty()) || (u.kind == Ins::NORMAL && u.op == "RET" && !u.a.empty())) continue;      // a conditional exit: the way down to here is the way that stays
          if (u.kind != Ins::NORMAL || u.vol) break;
          if (u.op == "LD" && u.a == "H" && u.b == q[2] && isOp(v[j - 1], "LD") && v[j - 1].a == "L" && v[j - 1].b == q[1] && !v[j - 1].vol) { ok = true; break; }
          if (u.op == "LD" && u.a == "L" && u.b == q[1] && isOp(v[j + 1], "LD") && v[j + 1].a == "H" && v[j + 1].b == q[2] && j + 1 < i) { ok = true; break; }
          if (u.op == "CALL" || u.op == "RST" || u.op == "JP" || u.op == "RET" || u.op == "HALT" || u.op == "EXX" || u.op == "EX" || ((u.op == "PUSH" || u.op == "POP") && u.a != "AF")) break;
          Eff e2 = effects(u);
          if (e2.unknown || (e2.wr & (rH | rL | pm))) break;
        }
        if (!ok) continue;
        // the copy has to be the one still valid at the INC: j is the second LD of the pair (or the first, the check above); nothing in between changed it
        v[i] = mk(c.op.c_str(), q[0], "", c.cmt);
        v.erase(v.begin() + i + 1, v.begin() + i + 3);
        return true;
      }
    }
    // LD L,E ; LD H,D ; LD A,(HL) / LD (HL),r   (HL dead afterwards)  ->  LD A,(DE) / LD A,r ; LD (DE),A   (the same for BC; A must be free for the second form)
    if (c.op == "LD" && c.a == "L" && i + 2 < n && (c.b == "E" || c.b == "C") && isOp(v[i + 1], "LD") && v[i + 1].a == "H" && v[i + 1].b == (c.b == "E" ? "D" : "B") && isOp(v[i + 2], "LD") &&
        !c.vol && !v[i + 1].vol && !v[i + 2].vol && !(g.out[i + 2] & (rH | rL))) {
      const std::string P = c.b == "E" ? "(DE)" : "(BC)";
      const Ins& u = v[i + 2];
      if (u.a == "A" && u.b == "(HL)") { v[i] = mk("LD", "A", P, u.cmt); v.erase(v.begin() + i + 1, v.begin() + i + 3); return true; }
      if (u.a == "(HL)" && u.b == "A") { v[i] = mk("LD", P, "A", u.cmt); v.erase(v.begin() + i + 1, v.begin() + i + 3); return true; }
      if (!(g.out[i + 2] & rA) && !(g.out[i + 2] & FLG & 0)) {
        Opd src = parseOpd(u.b);
        if (u.a == "(HL)" && (src.k == Opd::R8 || src.k == Opd::IMM) && u.b != "A" && u.b != "H" && u.b != "L") {
          Ins ld = mk("LD", "A", u.b, u.cmt), st = mk("LD", P, "A");
          v.erase(v.begin() + i, v.begin() + i + 3);
          v.insert(v.begin() + i, {ld, st});
          return true;
        }
        if (u.b == "(HL)" && parseOpd(u.a).k == Opd::R8 && u.a != "A" && u.a != "H" && u.a != "L") {
          Ins ld = mk("LD", "A", P, u.cmt), st = mk("LD", u.a, "A");
          v.erase(v.begin() + i, v.begin() + i + 3);
          v.insert(v.begin() + i, {ld, st});
          return true;
        }
      }
    }
    // LD A,x ; LD r,A   (A dead afterwards)  ->  LD r,x
    if (c.op == "LD" && c.a == "A" && hasNext && v[i + 1].op == "LD" && v[i + 1].b == "A" && v[i + 1].a != "A" && parseOpd(v[i + 1].a).k == Opd::R8 && !(g.out[i + 1] & rA)) {
      Opd x = parseOpd(c.b);
      if (x.k == Opd::R8 || x.k == Opd::IDX || x.k == Opd::IMM || (x.k == Opd::IND && c.b == "(HL)")) {
        Ins r = mk("LD", v[i + 1].a, c.b, c.cmt.empty() ? v[i + 1].cmt : c.cmt);
        v[i] = r; v.erase(v.begin() + i + 1); return true;
      }
    }
    // LD r,n ; LD (IX+d)/(HL),r  (r dead afterwards)  ->  LD (..),n
    if (c.op == "LD" && parseOpd(c.a).k == Opd::R8 && parseOpd(c.b).k == Opd::IMM && hasNext && v[i + 1].op == "LD" && v[i + 1].b == c.a && !(g.out[i + 1] & bitOf(parseOpd(c.a).r8))) {
      Opd t = parseOpd(v[i + 1].a);
      if (t.k == Opd::IDX || (t.k == Opd::IND && v[i + 1].a == "(HL)")) {
        v[i] = mk("LD", v[i + 1].a, c.b, c.cmt.empty() ? v[i + 1].cmt : c.cmt); v.erase(v.begin() + i + 1); return true;
      }
    }
    // XOR A ; LD (IX+d),A  (A and flags dead)  ->  LD (IX+d),0
    if (c.op == "XOR" && c.a == "A" && hasNext && v[i + 1].op == "LD" && v[i + 1].b == "A" && parseOpd(v[i + 1].a).k == Opd::IDX && !(g.out[i + 1] & (rA | FLG))) {
      v[i] = mk("LD", v[i + 1].a, "0", v[i + 1].cmt); v.erase(v.begin() + i + 1); return true;
    }
    // chains of constants on A:
    //   ADD A,k1 ; ADD A,k2 / SUB k / INC A / DEC A (any mix)  ->  one ADD A,k / SUB k / INC A / DEC A     (the carry and the other flags dead afterwards)
    //   AND k1 ; AND k2  /  OR k1 ; OR k2  /  XOR k1 ; XOR k2  ->  one with k1&k2 / k1|k2 / k1^k2          (the flags are those of the result either way)
    if (c.kind == Ins::NORMAL && !c.vol && i + 1 < n && v[i + 1].kind == Ins::NORMAL && !v[i + 1].vol) {
      auto delta = [&](const Ins& x, int& k) {
        if (isOp(x, "ADD") && x.a == "A" && parseNum(x.b, k)) { k &= 255; return true; }
        if (isOp(x, "SUB") && x.b.empty() && parseNum(x.a, k)) { k = (-k) & 255; return true; }
        if (isOp(x, "INC") && x.a == "A") { k = 1; return true; }
        if (isOp(x, "DEC") && x.a == "A") { k = 255; return true; }
        return false;
      };
      int k1, k2;
      if (delta(c, k1) && delta(v[i + 1], k2) && !(g.out[i + 1] & FLG)) {
        const int d = (k1 + k2) & 255;
        const std::string cm = c.cmt;
        if (d == 0) { v.erase(v.begin() + i, v.begin() + i + 2); return true; }
        Ins r = d == 1 ? mk("INC", "A") : d == 255 ? mk("DEC", "A") : d < 128 ? mk("ADD", "A", std::to_string(d)) : mk("SUB", std::to_string(256 - d));
        r.cmt = cm; r.lvl = c.lvl;
        v.erase(v.begin() + i, v.begin() + i + 2);
        v.insert(v.begin() + i, r);
        return true;
      }
      if ((c.op == "AND" || c.op == "OR" || c.op == "XOR") && v[i + 1].op == c.op && c.b.empty() && v[i + 1].b.empty() && parseNum(c.a, k1) && parseNum(v[i + 1].a, k2)) {
        k1 &= 255; k2 &= 255;
        const int d = c.op == "AND" ? (k1 & k2) : c.op == "OR" ? (k1 | k2) : (k1 ^ k2);
        const Ins r1 = c;
        v[i + 1].a = std::to_string(d);
        v[i + 1].cmt = r1.cmt;
        v.erase(v.begin() + i);
        return true;
      }
    }
    // a constant added to HL on top of a run of INC / DEC HL:   INC HL x a ; LD rr,k ; ADD HL,rr ; DEC HL x b   ->   LD rr,k+a-b ; ADD HL,rr   (or a few INC / DEC HL)
    if (c.kind == Ins::NORMAL && !c.vol && c.op == "LD" && (c.a == "DE" || c.a == "BC") && i + 1 < n && isOp(v[i + 1], "ADD") && v[i + 1].a == "HL" && v[i + 1].b == c.a && !v[i + 1].vol) {
      int k;
      if (parseNum(c.b, k)) {
        int from = i, to = i + 2, net = k;
        while (from > 0 && v[from - 1].kind == Ins::NORMAL && !v[from - 1].vol && (isOp(v[from - 1], "INC") || isOp(v[from - 1], "DEC")) && v[from - 1].a == "HL") { net += isOp(v[from - 1], "INC") ? 1 : -1; from--; }
        while (to < n && v[to].kind == Ins::NORMAL && !v[to].vol && (isOp(v[to], "INC") || isOp(v[to], "DEC")) && v[to].a == "HL") { net += isOp(v[to], "INC") ? 1 : -1; to++; }
        const M mr = c.a == "DE" ? (rD | rE) : (rB | rC);
        if ((from < i || to > i + 2) && !(g.out[to - 1] & (mr | fC | fH))) {
          net &= 0xFFFF;
          const int sn = net >= 0x8000 ? net - 0x10000 : net;
          std::vector<Ins> r;
          if (sn >= -3 && sn <= 3) { for (int t = 0; t < std::abs(sn); t++) r.push_back(mk(sn > 0 ? "INC" : "DEC", "HL")); }
          else { r.push_back(mk("LD", c.a, std::to_string(net))); r.push_back(mk("ADD", "HL", c.a)); }
          v.erase(v.begin() + from, v.begin() + to);
          v.insert(v.begin() + from, r.begin(), r.end());
          return true;
        }
      }
    }
    // OR A / AND A with dead flags, or right after something that set the same flags
    if ((c.op == "OR" || c.op == "AND") && c.a == "A") {
      if (!(live & FLG)) { v.erase(v.begin() + i); return true; }
      if (i > 0 && v[i - 1].kind == Ins::NORMAL && (v[i - 1].op == "AND" || v[i - 1].op == "OR" || v[i - 1].op == "XOR") && !(live & fH)) { v.erase(v.begin() + i); return true; }
    }
    // LD A,0 -> XOR A
    if (c.op == "LD" && c.a == "A" && numIs(c.b, 0) && !(live & FLG)) { c.op = "XOR"; c.a = "A"; c.b = ""; return true; }
    // CP 0 -> OR A
    if (c.op == "CP" && numIs(c.a, 0) && !(live & (fP | fH))) { c.op = "OR"; c.a = "A"; return true; }
    // SUB 1 / ADD A,1 -> DEC A / INC A (the carry is dead)
    if (c.op == "SUB" && numIs(c.a, 1) && !(live & fC)) { c.op = "DEC"; c.a = "A"; return true; }
    if (c.op == "ADD" && c.a == "A" && numIs(c.b, 1) && !(live & fC)) { c.op = "INC"; c.a = "A"; c.b = ""; return true; }
    if (c.op == "CP" && numIs(c.a, 1) && !(live & (fC | rA))) { c.op = "DEC"; c.a = "A"; return true; }
    // LD A,(IX+d) ; INC A / DEC A ; LD (IX+d),A  (A dead)  ->  INC/DEC (IX+d)
    if (c.op == "LD" && c.a == "A" && parseOpd(c.b).k == Opd::IDX && i + 2 < n && v[i + 1].kind == Ins::NORMAL && v[i + 2].kind == Ins::NORMAL &&
        (v[i + 1].op == "INC" || v[i + 1].op == "DEC") && v[i + 1].a == "A" && v[i + 2].op == "LD" && v[i + 2].a == c.b && v[i + 2].b == "A" && !(g.out[i + 2] & rA)) {
      v[i] = mk(v[i + 1].op.c_str(), c.b, "", c.cmt); v.erase(v.begin() + i + 1, v.begin() + i + 3); return true;
    }

    if (level >= 3 && (c.lvl >= 0 ? c.lvl : fnLevel) >= 3) {
      // runs of shifts of A by a constant, with every flag dead afterwards
      bool srl = c.op == "SRL" && c.a == "A", shl = (c.op == "SLA" && c.a == "A") || (c.op == "ADD" && c.a == "A" && c.b == "A");
      if ((srl || shl) && !(g.out[i] & FLG)) {
        int run = 1;
        auto same = [&](const Ins& x) { return x.kind == Ins::NORMAL && (srl ? (x.op == "SRL" && x.a == "A") : ((x.op == "SLA" && x.a == "A") || (x.op == "ADD" && x.a == "A" && x.b == "A"))); };
        while (i + run < n && same(v[i + run])) run++;
        if (i > 0 && same(v[i - 1])) continue;                       // handle a run from its start
        int last = i + run - 1;
        if (!(g.out[last] & FLG) && ((srl && run >= 2) || (shl && run >= 5))) {
          std::vector<Ins> repl;
          if (run >= 8) repl.push_back(mk("XOR", "A"));
          else {
            int rot = std::min(run, 8 - run);
            // right shift: RRCA x run, or RLCA x (8-run); left shift: RLCA x run, or RRCA x (8-run)
            bool useRight = srl ? (run <= 8 - run) : (8 - run < run);
            for (int t = 0; t < rot; t++) repl.push_back(mk(useRight ? "RRCA" : "RLCA"));
            int mask = srl ? (0xFF >> run) : ((0xFF << run) & 0xFF);
            char buf[16]; snprintf(buf, sizeof buf, "0x%02X", mask);
            repl.push_back(mk("AND", buf));
          }
          v.erase(v.begin() + i, v.begin() + i + run);
          v.insert(v.begin() + i, repl.begin(), repl.end());
          return true;
        }
      }
    }
  }
  return false;
}

// ---------------------------------------------------------------------------------------------- pass 4: branches
inline int skipLabels(const std::vector<Ins>& v, int i) { while (i < (int)v.size() && v[i].kind == Ins::LABEL) i++; return i; }

inline bool branches(std::vector<Ins>& v) {
  // what follows a jump or RET that is not conditional, up to the next label (or raw asm), can never run
  for (int i = 0; i + 1 < (int)v.size(); i++) {
    const Ins& c = v[i];
    const bool jump = (c.kind == Ins::BRANCH && (c.op == "JP" || c.op == "JR") && c.a.empty()) ||
                      (c.kind == Ins::NORMAL && (c.op == "RET" || c.op == "RETI" || c.op == "RETN") && c.a.empty()) || (c.kind == Ins::NORMAL && c.op == "JP");
    if (!jump) continue;
    int j = i + 1;
    while (j < (int)v.size() && (v[j].kind == Ins::NORMAL || v[j].kind == Ins::BRANCH)) j++;
    if (j > i + 1) { v.erase(v.begin() + i + 1, v.begin() + j); return true; }
  }
  std::map<std::string, int> labelAt;
  for (int i = 0; i < (int)v.size(); i++) if (v[i].kind == Ins::LABEL) labelAt[v[i].op] = i;
  for (int i = 0; i < (int)v.size(); i++) {
    Ins& c = v[i];
    if (c.kind != Ins::BRANCH || c.op != "JP") continue;
    auto it = labelAt.find(c.b);
    if (it == labelAt.end()) continue;
    int t = skipLabels(v, it->second);
    if (t >= (int)v.size()) continue;
    const Ins& d = v[t];
    // jump threading: the target is itself an unconditional jump
    if (d.kind == Ins::BRANCH && d.op == "JP" && d.a.empty() && d.b != c.b && labelAt.count(d.b) && skipLabels(v, labelAt[d.b]) != t) { c.b = d.b; return true; }
    // jump to a RET
    if (d.kind == Ins::NORMAL && d.op == "RET" && d.a.empty()) {
      if (c.a.empty()) { Ins r = mk("RET", "", "", c.cmt); v[i] = r; return true; }
      Ins r = mk("RET", c.a, "", c.cmt); v[i] = r; return true;
    }
    // Jcc X ; JP Y ; X:   ->   Jncc Y
    if (!c.a.empty() && i + 1 < (int)v.size() && v[i + 1].kind == Ins::BRANCH && v[i + 1].op == "JP" && v[i + 1].a.empty() && !invCond(c.a).empty()) {
      int j = i + 2;
      bool hit = false;
      while (j < (int)v.size() && v[j].kind == Ins::LABEL) { if (v[j].op == c.b) hit = true; j++; }
      if (hit) { c.a = invCond(c.a); c.b = v[i + 1].b; v.erase(v.begin() + i + 1); return true; }
    }
  }
  return false;
}



// is something the loop test computed (A, the flags) still read at the label?  (then the entry jump through the test is needed)
inline bool liveAtLabel(const std::vector<Ins>& v, const std::string& lbl, M retLive, M mask) {
  Graph g;
  liveness(v, retLive, g);
  auto it = g.labelAt.find(lbl);
  return it == g.labelAt.end() || (g.out[it->second] & mask);
}

// the loop is entered with a counter that is known to pass the first test:  LD r,k ... [LD A,r ; CP n ; J(R) C,body] with k < n  -> no entry jump
inline bool firstRoundCertain(const std::vector<Ins>& before, const std::vector<Ins>& T, const std::string& continueCond) {
  if (continueCond != "C" || T.size() != 2 || !isOp(T[0], "LD") || T[0].a != "A" || !isOp(T[1], "CP")) return false;
  const std::string r = T[0].b;
  int n, k;
  if (regIndex(r) < 0 || r == "A" || !parseNum(T[1].a, n) || n < 0 || n > 255) return false;
  const M rm = bitOf(regIndex(r));
  for (int j = (int)before.size() - 1, steps = 0; j >= 0 && steps < 12; j--, steps++) {
    const Ins& u = before[j];
    if (u.kind != Ins::NORMAL || u.vol) return false;
    if (isOp(u, "LD") && u.a == r) return parseNum(u.b, k) && k >= 0 && k < n && parseOpd(u.b).k == Opd::IMM;
    if (u.op == "CALL" || u.op == "RST" || u.op == "JP" || u.op == "RET") return false;
    Eff e = effects(u);
    if (e.unknown || (e.wr & rm)) return false;
    if (u.op == "LDIR" || u.op == "LDDR" || u.op == "EXX" || u.op == "POP") return false;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------- pass 5: loop inversion (-O2)
//   L: T ; Jcc X ; B ; JP L ; X:      ->      JP L ; Lb: B ; L: T ; Jncc Lb ; X:
inline bool invertLoops(std::vector<Ins>& v, int fnLevel, M retLive) {
  std::set<std::string> names;
  for (auto& c : v) if (c.kind == Ins::LABEL) names.insert(c.op);
  const int n = (int)v.size();
  for (int l0 = 0; l0 < n; l0++) {
    if (v[l0].kind != Ins::LABEL) continue;
    if ((v[l0].lvl >= 0 ? v[l0].lvl : fnLevel) < 3) continue;
    const std::string L = v[l0].op;
    int k = l0 + 1;
    while (k < n && v[k].kind == Ins::NORMAL && v[k].op != "RET" && v[k].op != "JP" && v[k].op != "CALL" && v[k].op != "RST") k++;
    if (k == l0 + 1 || k >= n) continue;
    if (v[k].kind == Ins::NORMAL && v[k].op == "RET" && !v[k].a.empty() && !invCond(v[k].a).empty()) {
      // the exit is a `RET cc`:   L: T ; RET cc ; B ; JP L      ->      JP L ; Lb: B ; L: T ; Jncc Lb ; RET
      int e = -1;
      for (int j = k + 1; j < n; j++) if (v[j].kind == Ins::BRANCH && v[j].op == "JP" && v[j].a.empty() && v[j].b == L) e = j;
      if (e <= k + 1) continue;
      bool clean = true;                                                       // the loop is one piece: no other function label, no return in the middle that would be missed
      for (int j = k + 1; j < e; j++) if (v[j].kind == Ins::RAW) clean = false;
      if (!clean) continue;
      std::string Lb = L + "b";
      while (names.count(Lb)) Lb += "b";
      names.insert(Lb);
      std::vector<Ins> out(v.begin(), v.begin() + l0);
      Ins entry; entry.kind = Ins::BRANCH; entry.op = "JP"; entry.b = L; entry.lvl = v[l0].lvl;
      const bool skipEntry = firstRoundCertain(out, std::vector<Ins>(v.begin() + l0 + 1, v.begin() + k), invCond(v[k].a));
      if (!skipEntry) out.push_back(entry);
      Ins lb; lb.kind = Ins::LABEL; lb.op = Lb; lb.lvl = v[l0].lvl; out.push_back(lb);
      out.insert(out.end(), v.begin() + k + 1, v.begin() + e);                 // body
      out.push_back(v[l0]);                                                    // L:
      out.insert(out.end(), v.begin() + l0 + 1, v.begin() + k);                // T
      Ins back; back.kind = Ins::BRANCH; back.op = "JP"; back.a = invCond(v[k].a); back.b = Lb; back.lvl = v[k].lvl; out.push_back(back);
      Ins rt = v[k]; rt.a.clear(); out.push_back(rt);                          // the exit
      out.insert(out.end(), v.begin() + e + 1, v.end());
      if (skipEntry && liveAtLabel(out, Lb, retLive, rA | FLG)) out.insert(out.begin() + l0, entry);        // the body wants what the test leaves behind
      v.swap(out);
      return true;
    }
    // the two-branch equality test of a 16 bit counter:   L: T1 ; JR NZ,S ; T2 (2 instructions) ; JR Z,X ; S: body ; JP L ; X:
    //   ->   JP L ; Lb: body ; L: T1 ; JR NZ,Lb ; T2 ; JR NZ,Lb ; X:
    if (v[k].kind == Ins::BRANCH && v[k].op == "JP" && v[k].a == "NZ" && k + 4 < n && v[k + 1].kind == Ins::NORMAL && v[k + 2].kind == Ins::NORMAL && v[k + 1].op != "CALL" && v[k + 2].op != "CALL" &&
        v[k + 3].kind == Ins::BRANCH && v[k + 3].op == "JP" && v[k + 3].a == "Z" && v[k + 4].kind == Ins::LABEL && v[k + 4].op == v[k].b) {
      const std::string S = v[k].b, X = v[k + 3].b;
      int refs = 0;
      for (auto& u : v) if (u.kind == Ins::BRANCH && u.b == S) refs++;
      int m = -1;
      for (int j = k + 5; j < n; j++) if (v[j].kind == Ins::LABEL && v[j].op == X) { m = j; break; }
      if (refs == 1 && m > 0) {
        int e = m - 1;
        while (e > k + 4 && v[e].kind == Ins::LABEL) e--;
        if (e > k + 4 && v[e].kind == Ins::BRANCH && v[e].op == "JP" && v[e].a.empty() && v[e].b == L) {
          std::string Lb = L + "b";
          while (names.count(Lb)) Lb += "b";
          names.insert(Lb);
          std::vector<Ins> out(v.begin(), v.begin() + l0);
          Ins entry; entry.kind = Ins::BRANCH; entry.op = "JP"; entry.b = L; entry.lvl = v[l0].lvl;
          out.push_back(entry);
          Ins lb; lb.kind = Ins::LABEL; lb.op = Lb; lb.lvl = v[l0].lvl; out.push_back(lb);
          out.insert(out.end(), v.begin() + k + 5, v.begin() + e);             // body (S: is gone)
          out.push_back(v[l0]);                                                // L:
          out.insert(out.end(), v.begin() + l0 + 1, v.begin() + k);            // T1
          Ins b1 = v[k]; b1.b = Lb; out.push_back(b1);
          out.push_back(v[k + 1]); out.push_back(v[k + 2]);                    // T2
          Ins b2 = v[k + 3]; b2.a = "NZ"; b2.b = Lb; out.push_back(b2);
          out.insert(out.end(), v.begin() + e + 1, v.end());                   // X: and the rest
          v.swap(out);
          return true;
        }
      }
      continue;
    }
    if (!(v[k].kind == Ins::BRANCH && v[k].op == "JP" && !v[k].a.empty() && !invCond(v[k].a).empty())) continue;
    const std::string X = v[k].b;
    // the end of the loop: label X directly after `JP L`
    int m = -1;
    for (int j = k + 1; j < n; j++) if (v[j].kind == Ins::LABEL && v[j].op == X) { m = j; break; }
    if (m < 0) continue;
    int e = m - 1;
    while (e > k && v[e].kind == Ins::LABEL) e--;
    if (!(e > k && v[e].kind == Ins::BRANCH && v[e].op == "JP" && v[e].a.empty() && v[e].b == L)) continue;
    // nothing between the labels L..test may be a jump target other than L itself (T is straight line code)
    std::string Lb = L + "b";
    while (names.count(Lb)) Lb += "b";
    names.insert(Lb);
    std::vector<Ins> T(v.begin() + l0 + 1, v.begin() + k);
    Ins test = v[k];
    std::vector<Ins> out(v.begin(), v.begin() + l0);                        // everything before the loop
    Ins entry; entry.kind = Ins::BRANCH; entry.op = "JP"; entry.b = L;
    const bool skipEntry = firstRoundCertain(out, T, invCond(test.a));
    if (!skipEntry) out.push_back(entry);
    Ins lb; lb.kind = Ins::LABEL; lb.op = Lb; out.push_back(lb);
    out.insert(out.end(), v.begin() + k + 1, v.begin() + e);                // body
    out.push_back(v[l0]);                                                    // L: (continue / entry target)
    out.insert(out.end(), T.begin(), T.end());
    Ins back = test; back.a = invCond(test.a); back.b = Lb; out.push_back(back);
    out.insert(out.end(), v.begin() + e + 1, v.end());                      // labels X ... and the rest
    if (skipEntry && liveAtLabel(out, Lb, retLive, rA | FLG)) out.insert(out.begin() + l0, entry);          // the body wants what the test leaves behind
    v.swap(out);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------- pass 5b: DJNZ loops (-O2)
//   A counter in B that nothing else changes is a DJNZ loop. Two shapes (the exit is `RET cc` or a jump to X, right behind the loop):
//     count down   L: LD A,B ; OR B ; Z-exit ; body ; DEC B ; JP L           ->   LD A,B ; OR B ; Z-exit ; L: body ; DJNZ L [; RET]
//     count up     LD B,k ; L: LD A,B ; CP n ; NC-exit ; body ; INC B ; JP L  ->   LD B,n-k ; L: body ; DJNZ L [; RET]      (body does not use B)
//   The exit leaves A, B and the flags different (DJNZ does not touch them), so the loop is only changed when they are dead there.
//   L must be reached by the loop's own jump only (no `continue` to the header).
inline bool touchesB(const Ins& c, bool& rd, bool& wr) {
  rd = wr = false;
  if (c.kind == Ins::LABEL) return false;
  if (c.kind == Ins::RAW) { rd = wr = true; return true; }
  if (c.kind == Ins::BRANCH) { if (c.op == "DJNZ") rd = wr = true; return rd; }
  const std::string& o = c.op;
  if (o == "CALL" || o == "RST" || o == "JP") {
    if (o == "JP" && c.a.empty() && c.b.empty()) { rd = wr = true; return true; }
    if (!c.clobKnown || (c.clob & rB)) wr = true;
    if (!c.usesKnown || (c.uses & rB)) rd = true;
    return rd || wr;
  }
  if (o == "LDIR" || o == "LDDR" || o == "LDI" || o == "LDD" || o == "CPIR" || o == "CPDR" || o == "CPI" || o == "CPD" || o == "INIR" || o == "OTIR" ||
      o == "INI" || o == "IND" || o == "OTDR" || o == "OUTI" || o == "OUTD" || o == "INDR" || o == "EXX" || o == "HALT") { rd = wr = true; return true; }
  if (o == "IN" || o == "OUT") { if (c.a == "(C)" || c.b == "(C)") { rd = true; } }
  Eff e = effects(c);
  if (e.unknown) { rd = wr = true; return true; }
  if (e.rd & rB) rd = true;
  if (e.wr & rB) wr = true;
  return rd || wr;
}

// ---------------------------------------------------------------------------------------------- cost model
/** T-states of one instruction as the loops see it. Exact for everything with one timing (tests/costmodel.py checks every form the compiler writes
 *  against the emulator and the Zilog manual). Two kinds are counted by a rule, because the real cost depends on what runs:
 *    a conditional jump / call / return counts as taken half of the time: (taken + not taken + 1) / 2, so JR cc = 10 (12 / 7), DJNZ = 11 (13 / 8),
 *      RET cc = 8 (11 / 5), CALL cc = 14 (17 / 10); JP cc has one timing (10);
 *    a repeating block instruction (LDIR, LDDR, CPIR, ...) counts ONE iteration, 21: a run of n bytes really costs 21 n - 5.
 *  A branch is costed as the short JR form (12 unconditional): the long form (JP, 10) is only chosen later, when the addresses are known.
 *  The ones it does not know count 10 (RAW text counts 10 too). */
inline int tstates(const Ins& c) {
  if (c.kind == Ins::LABEL) return 0;
  if (c.kind == Ins::BRANCH) return c.op == "DJNZ" ? 11 : c.a.empty() ? 12 : 10;
  if (c.kind == Ins::RAW) return 10;
  const std::string &o = c.op, &a = c.a, &b = c.b;
  auto is16 = [](const std::string& x) { return x == "BC" || x == "DE" || x == "HL" || x == "SP" || x == "IX" || x == "IY"; };
  auto isX = [](const std::string& x) { return x == "IX" || x == "IY"; };
  auto ind = [](const std::string& x) { return x == "(HL)"; };
  auto idx = [](const std::string& x) { return InsUtil::isIdx(x); };
  auto half = [](const std::string& x) { return InsUtil::isHalf(x); };
  auto absm = [](const std::string& x) { return InsUtil::isMem(x) && !InsUtil::isRegInd(x) && !InsUtil::isIdx(x); };
  if (o == "LD") {
    if (is16(a)) {
      if (a == "SP" && (b == "HL" || b == "IX" || b == "IY")) return b == "HL" ? 6 : 10;
      if (absm(b)) return a == "HL" ? 16 : 20;
      return isX(a) ? 14 : 10;
    }
    if (is16(b) && absm(a)) return b == "HL" ? 16 : 20;
    if (idx(a) || idx(b)) return 19;
    if (half(a) || half(b)) return a == "IXL" || a == "IXH" || a == "IYL" || a == "IYH" ? (InsUtil::isReg8(b) || half(b) ? 8 : 11) : 8;     // LD IYL,A 8 / LD IYL,n 11 / LD A,IYL 8
    if (a == "A" && (b == "I" || b == "R")) return 9;
    if ((a == "I" || a == "R") && b == "A") return 9;
    if (a == "A" && (b == "(BC)" || b == "(DE)")) return 7;
    if (b == "A" && (a == "(BC)" || a == "(DE)")) return 7;
    if (absm(a) || absm(b)) return 13;
    if (ind(a)) return InsUtil::isReg8(b) ? 7 : 10;
    if (ind(b)) return 7;
    if (InsUtil::isReg8(b)) return 4;
    return 7;
  }
  if (o == "INC" || o == "DEC") return isX(a) ? 10 : is16(a) ? 6 : half(a) ? 8 : ind(a) ? 11 : idx(a) ? 23 : 4;
  if (o == "ADD" || o == "ADC" || o == "SBC") {
    if (a == "HL") return o == "ADD" ? 11 : 15;
    if (isX(a)) return 15;                                                                            // ADD IX,rr
    return InsUtil::isReg8(b) ? 4 : ind(b) ? 7 : idx(b) ? 19 : half(b) ? 8 : 7;
  }
  if (o == "SUB" || o == "AND" || o == "OR" || o == "XOR" || o == "CP") {
    const std::string& x = a;
    return InsUtil::isReg8(x) ? 4 : ind(x) ? 7 : idx(x) ? 19 : half(x) ? 8 : 7;
  }
  if (o == "EX") return a == "DE" || a == "AF" ? 4 : isX(b) ? 23 : 19;                                // EX DE,HL / EX AF,AF' 4, EX (SP),HL 19, EX (SP),IX 23
  if (o == "PUSH") return isX(a) ? 15 : 11;
  if (o == "POP") return isX(a) ? 14 : 10;
  if (o == "CALL") return b.empty() ? 17 : 14;                                                        // CALL cc: taken half of the time
  if (o == "RET") return a.empty() ? 10 : 8;
  if (o == "RETI" || o == "RETN") return 14;
  if (o == "RST") return 11;
  if (o == "JP") return a == "(HL)" ? 4 : a == "(IX)" || a == "(IY)" ? 8 : 10;
  if (o == "NEG") return 8;
  if (o == "SLA" || o == "SRL" || o == "SRA" || o == "RL" || o == "RR" || o == "RLC" || o == "RRC" || o == "SLL") return idx(a) ? 23 : ind(a) ? 15 : 8;
  if (o == "BIT") return idx(b) ? 20 : ind(b) ? 12 : 8;
  if (o == "SET" || o == "RES") return idx(b) ? 23 : ind(b) ? 15 : 8;
  if (o == "RLD" || o == "RRD") return 18;
  if (o == "LDIR" || o == "LDDR" || o == "CPIR" || o == "CPDR" || o == "INIR" || o == "INDR" || o == "OTIR" || o == "OTDR") return 21;     // one iteration (21 n - 5 for n)
  if (o == "LDI" || o == "LDD" || o == "CPI" || o == "CPD" || o == "INI" || o == "IND" || o == "OUTI" || o == "OUTD") return 16;
  if (o == "IN" || o == "OUT") return a == "(C)" || b == "(C)" ? 12 : 11;
  if (o == "IM") return 8;
  return 4;
}
inline int bytesOf(const Ins& c) {
  if (c.kind == Ins::LABEL) return 0;
  if (c.kind == Ins::BRANCH) return c.op == "DJNZ" || !c.isLong ? 2 : 3;
  if (c.kind == Ins::RAW) return 3;
  const int s = InsUtil::size(c.op, c.a, c.b);
  return s < 0 ? 3 : s;
}

/** The cost of a function body as the optimiser's profitability checks see it: the instruction costs above, added up with the loop weight.
 *  An instruction inside a loop counts x8, inside two nested loops x64, and deeper no more (there is no trip count analysis). A loop is a
 *  label that a later branch jumps back to; several jumps back to one label are one loop (the one that reaches furthest). `bytes` gets the size.
 *  once = true: every instruction counts once (T-states of one straight pass through the code, not of a run). */
inline int weighted(const std::vector<Ins>& v, int* bytes, bool once = false) {
  const int n = (int)v.size();
  std::vector<int> depth(n, 0);
  std::map<std::string, int> at;
  for (int i = 0; i < n; i++) if (v[i].kind == Ins::LABEL) at[v[i].op] = i;
  std::map<int, int> loopEnd;                                    // loop head -> its last back edge: two jumps back to one label are one loop, not two nested ones
  for (int j = 0; j < n; j++) if (v[j].kind == Ins::BRANCH && !v[j].b.empty()) { auto it = at.find(v[j].b); if (it != at.end() && it->second <= j) { int& e = loopEnd[it->second]; e = std::max(e, j); } }
  for (auto& l : loopEnd) for (int k = l.first; k <= l.second; k++) depth[k]++;
  long t = 0; int b = 0;
  for (int i = 0; i < n; i++) { int w = 1; if (!once) for (int d = 0; d < std::min(depth[i], 2); d++) w *= 8; t += (long)tstates(v[i]) * w; b += bytesOf(v[i]); }
  if (bytes) *bytes = b;
  return (int)std::min<long>(t, 1000000);
}

// ---------------------------------------------------------------------------------------------- a pair that lives in HL while a loop runs
/**
 * A pointer or an accumulator in DE / BC is mostly used through HL: `LD L,E ; LD H,D ; ... ; LD E,L ; LD D,H`, and a pointer needs
 * `INC DE` next to every `INC HL` that walks over a field. Inside a loop of straight code HL can be the pair instead:
 *
 *   `LD L,E ; LD H,D` costs nothing when HL already is the pointer, `INC DE` costs nothing (the difference d = HL - DE is tracked, and HL
 *   is brought back where the next use wants it with INC / DEC HL), `LD E,L ; LD D,H` costs nothing either.
 *
 * Conditions: HL is dead at the top of the loop, nothing else in the loop mentions the pair (an `(DE)` access with HL = DE is turned into
 * `(HL)`), no call / label / jump into it; at an exit where the pair is still wanted it is written back (the exit label is entered from
 * this one jump only). Done when a round gets cheaper.
 */
inline bool pairInHL(std::vector<Ins>& v, int fnLevel, M retLive) {
  const int n = (int)v.size();
  std::map<std::string, int> refs;
  for (auto& c : v) if (c.kind == Ins::BRANCH && !c.b.empty()) refs[c.b]++;
  Graph g;
  bool haveG = false;
  for (int l0 = 0; l0 < n; l0++) {
    if (v[l0].kind != Ins::LABEL) continue;
    if ((v[l0].lvl >= 0 ? v[l0].lvl : fnLevel) < 2) continue;
    const std::string L = v[l0].op;
    if (refs[L] != 1) continue;
    int m = -1;
    for (int j = l0 + 1; j < n; j++) if (v[j].kind == Ins::BRANCH && v[j].op == "JP" && v[j].a.empty() && v[j].b == L) { m = j; break; }
    if (m < 0 || m - l0 < 3) continue;
    // straight code with conditional exits only
    bool shape = true;
    for (int j = l0 + 1; j < m && shape; j++) {
      const Ins& c = v[j];
      if (c.kind == Ins::LABEL) {                                          // only a skip: `JR cc,S` earlier in the loop is its one reference
        bool fwd = refs[c.op] == 1;
        if (fwd) { fwd = false; for (int t = l0 + 1; t < j; t++) if (v[t].kind == Ins::BRANCH && v[t].b == c.op) fwd = true; }
        if (!fwd) shape = false;
      }
      else if (c.kind == Ins::RAW) shape = false;
      else if (c.kind == Ins::BRANCH && (c.a.empty() || c.op == "DJNZ" || c.b.empty())) shape = false;
      else if (c.kind == Ins::NORMAL && (c.op == "CALL" || c.op == "RST" || c.op == "JP" || c.op == "RET" || c.op == "PUSH" || c.op == "POP" || c.op == "EXX" || c.op == "HALT") && !(c.op == "RET" && !c.a.empty())) shape = false;
      else if (c.vol) shape = false;
    }
    if (!shape) continue;
    if (!haveG) { liveness(v, retLive, g); haveG = true; }
    if (g.out[l0] & (rH | rL)) continue;                                   // HL carries a value around the loop
    for (int pi = 0; pi < 2; pi++) {
      const std::string PP = pi == 0 ? "DE" : "BC", pl = pi == 0 ? "E" : "C", ph = pi == 0 ? "D" : "B", indP = pi == 0 ? "(DE)" : "(BC)";
      const M pm = pi == 0 ? (rD | rE) : (rB | rC);
      int d = 0;
      bool dU = false, ok = true, used = false;
      std::vector<Ins> nb;
      std::vector<std::pair<int, std::vector<Ins>>> landing;               // (index of an exit label, what follows it)
      auto adj = [&](int delta) {
        for (int t = 0; t < delta; t++) nb.push_back(mk("INC", "HL"));
        for (int t = 0; t < -delta; t++) nb.push_back(mk("DEC", "HL"));
      };
      std::map<std::string, std::pair<int, bool>> skips;                   // label inside the loop -> (d, dU) where the jump to it happened
      for (int i = l0 + 1; i < m && ok; i++) {
        const Ins& c = v[i];
        if (c.kind == Ins::LABEL) {
          auto it = skips.find(c.op);
          if (it == skips.end() || it->second.first != d || it->second.second != dU) { ok = false; break; }
          nb.push_back(c);
          continue;
        }
        if (c.kind == Ins::BRANCH || (c.kind == Ins::NORMAL && c.op == "RET")) {
          bool want = false;
          if (c.kind == Ins::NORMAL) want = (retLive & pm) != 0;
          else {
            auto it = g.labelAt.find(c.b);
            if (it == g.labelAt.end()) { ok = false; break; }
            if (it->second > i && it->second < m) { skips[c.b] = {d, dU}; nb.push_back(c); continue; }    // a skip inside the loop
            want = (g.out[it->second] & pm) != 0;
            if (want) {
              const int x = it->second;
              const bool entered = x > 0 && !((v[x - 1].kind == Ins::BRANCH && v[x - 1].a.empty() && v[x - 1].op == "JP") || (v[x - 1].kind == Ins::NORMAL && v[x - 1].op == "RET" && v[x - 1].a.empty()));
              if (refs[c.b] != 1 || entered || dU || d != 0) { ok = false; break; }
              landing.push_back({x, {mk("LD", pl, "L"), mk("LD", ph, "H")}});
            }
          }
          if (want && c.kind == Ins::NORMAL) { ok = false; break; }
          nb.push_back(c);
          continue;
        }
        // LD L,pl ; LD H,ph  (either order): HL becomes the pair again
        auto pair2 = [&](const char* x1, const std::string& y1, const char* x2, const std::string& y2) {
          return i + 1 < m && isOp(c, "LD") && c.a == x1 && c.b == y1 && isOp(v[i + 1], "LD") && v[i + 1].a == x2 && v[i + 1].b == y2 && !v[i + 1].vol;
        };
        if (pair2("L", pl, "H", ph) || pair2("H", ph, "L", pl)) {
          if (dU) { ok = false; break; }
          adj(-d); d = 0; used = true; i++; continue;
        }
        if (pair2(pl.c_str(), "L", ph.c_str(), "H") || pair2(ph.c_str(), "H", pl.c_str(), "L")) { d = 0; dU = false; used = true; i++; continue; }
        if ((isOp(c, "INC") || isOp(c, "DEC")) && c.a == PP) { if (dU) { ok = false; break; } d += isOp(c, "INC") ? -1 : 1; used = true; continue; }
        if ((isOp(c, "INC") || isOp(c, "DEC")) && c.a == "HL") { if (!dU) d += isOp(c, "INC") ? 1 : -1; nb.push_back(c); continue; }
        const Eff e = effects(c);
        if (e.unknown) { ok = false; break; }
        if ((e.rd | e.wr) & pm) {
          Ins t = c;
          bool done = false;
          if (isOp(c, "LD") && !dU && d == 0) {
            if (c.a == "A" && c.b == indP) { t.b = "(HL)"; done = true; }
            else if (c.b == "A" && c.a == indP) { t.a = "(HL)"; done = true; }
          }
          if (!done) { ok = false; break; }
          used = true;
          nb.push_back(t);
          continue;
        }
        if (e.wr & (rH | rL)) dU = true;
        nb.push_back(c);
      }
      if (!ok || !used || dU) continue;
      adj(-d);                                                             // back where the top of the loop expects the pair
      // is a round cheaper?
      int oldT = 0, newT = 0, oldB = 0, newB = 0;
      for (int j = l0 + 1; j < m; j++) { oldT += tstates(v[j]); oldB += bytesOf(v[j]); }
      for (auto& c : nb) { newT += tstates(c); newB += bytesOf(c); }
      if (newT >= oldT) continue;
      if (newB > oldB + 2) continue;                                       // (the copy in front of the loop is paid once: 2 bytes)
      std::vector<Ins> out(v.begin(), v.begin() + l0);
      Ins c1 = mk("LD", "L", pl), c2 = mk("LD", "H", ph);
      c1.lvl = c2.lvl = v[l0].lvl;
      out.push_back(c1); out.push_back(c2);
      out.push_back(v[l0]);
      for (auto& c : nb) out.push_back(c);
      out.push_back(v[m]);
      for (int j = m + 1; j < n; j++) {
        out.push_back(v[j]);
        for (auto& lp : landing) if (lp.first == j) for (auto& c : lp.second) out.push_back(c);
      }
      v.swap(out);
      return true;
    }
  }
  return false;
}

inline bool djnzLoops(std::vector<Ins>& v, int fnLevel, M retLive) {
  const int n = (int)v.size();
  std::map<std::string, int> refs;
  for (auto& c : v) if (c.kind == Ins::BRANCH && !c.b.empty()) refs[c.b]++;
  Graph g;
  bool haveG = false;
  for (int l0 = 0; l0 < n; l0++) {
    if (v[l0].kind != Ins::LABEL) continue;
    if ((v[l0].lvl >= 0 ? v[l0].lvl : fnLevel) < 2) continue;
    const std::string L = v[l0].op;
    if (refs[L] != 1) continue;
    // the latch: the one jump back to L, with the counter step in front of it
    int m = -1;
    for (int j = l0 + 1; j < n; j++) if (v[j].kind == Ins::BRANCH && v[j].op == "JP" && v[j].a.empty() && v[j].b == L) { m = j; break; }
    if (m < 0 || m - 1 <= l0 + 3) continue;
    // the counter step is followed by pointer steps (INC HL ...): they do not touch it nor the flags, so the step can go last, where the DJNZ wants it
    if (v[m - 1].kind == Ins::NORMAL && (isOp(v[m - 1], "INC") || isOp(v[m - 1], "DEC")) && (v[m - 1].a == "HL" || v[m - 1].a == "DE" || v[m - 1].a == "BC")) {
      int q = m - 1;
      while (q > l0 + 4 && v[q].kind == Ins::NORMAL && !v[q].vol && (isOp(v[q], "INC") || isOp(v[q], "DEC")) && (v[q].a == "HL" || v[q].a == "DE" || v[q].a == "BC")) q--;
      if (q > l0 + 4 && v[q].kind == Ins::NORMAL && !v[q].vol && (isOp(v[q], "INC") || isOp(v[q], "DEC")) && v[q].a.size() == 1 && (v[q].a == "B" || v[q].a == "C" || v[q].a == "D" || v[q].a == "E")) {
        bool clash = false;                                                      // the pointer steps must not be the counter's own pair (INC BC after INC C)
        for (int t = q + 1; t < m; t++) if (v[t].a.find(v[q].a) != std::string::npos) clash = true;
        if (!clash) { std::rotate(v.begin() + q, v.begin() + q + 1, v.begin() + m); return true; }
      }
    }
    // a counting-up counter that sits in C / D / E while B is free: move it to B, the next round makes the DJNZ loop of it
    //   LD C,k ; L: LD A,C ; CP n ; JR NC,X ; body (no C, no B) ; INC C ; JP L      ->      the same with B     (C dead at X, B dead in front of the loop)
    if (isOp(v[m - 1], "INC") && (v[m - 1].a == "C" || v[m - 1].a == "D" || v[m - 1].a == "E") && m - 1 > l0 + 3) {
      const std::string rc = v[m - 1].a;
      const M mc = rc == "C" ? rC : rc == "D" ? rD : rE;
      const int t0 = l0 + 1;
      int nl = 0, k0 = 0;
      auto touches = [&](const Ins& x) {                                     // reads or writes the counter's register or B (a call: by what it is known to use / destroy)
        if (x.kind == Ins::NORMAL && (x.op == "CALL" || x.op == "RST" || x.op == "JP")) return !x.clobKnown || !x.usesKnown || ((x.clob | x.uses) & (mc | rB)) != 0;
        const Eff e = effects(x);
        return e.unknown || ((e.rd | e.wr) & (mc | rB)) != 0;
      };
      if (isOp(v[t0], "LD") && v[t0].a == "A" && v[t0].b == rc && isOp(v[t0 + 1], "CP") && parseNum(v[t0 + 1].a, nl) &&
          ((v[t0 + 2].kind == Ins::BRANCH && v[t0 + 2].a == "NC" && !v[t0 + 2].b.empty()) || (isOp(v[t0 + 2], "RET") && v[t0 + 2].a == "NC"))) {
        int j = l0 - 1;
        while (j >= 0 && v[j].kind == Ins::NORMAL && !(isOp(v[j], "LD") && v[j].a == rc)) {
          if (touches(v[j])) { j = -1; break; }
          j--;
        }
        bool ok = j >= 0 && isOp(v[j], "LD") && v[j].a == rc && v[j].kind == Ins::NORMAL && !v[j].vol && parseNum(v[j].b, k0) && k0 >= 0 && nl > k0 && nl <= 255;
        for (int q = l0 + 1; ok && q <= m; q++) {
          if (q == t0 || q == t0 + 1 || q == t0 + 2 || q == m - 1 || q == m) continue;
          if (v[q].kind == Ins::RAW || v[q].vol) { ok = false; break; }
          if (v[q].kind == Ins::LABEL) continue;
          if (v[q].kind == Ins::BRANCH) { if (v[q].a.empty() && v[q].op != "JP") ok = false; continue; }
          if (touches(v[q])) ok = false;
        }
        if (ok) {
          if (!haveG) { liveness(v, retLive, g); haveG = true; }
          M liveX;
          if (v[t0 + 2].kind == Ins::BRANCH) { auto it = g.labelAt.find(v[t0 + 2].b); if (it == g.labelAt.end()) ok = false; else liveX = g.out[it->second]; }
          else liveX = retLive;
          if (ok && ((liveX & (mc | rB)) || (g.out[j] & rB))) ok = false;
        }
        if (ok) {
          v[j].a = "B"; v[t0].b = "B"; v[m - 1].a = "B";
          return true;
        }
      }
    }
    const Ins& step = v[m - 1];
    const bool down = isOp(step, "DEC") && step.a == "B", up = isOp(step, "INC") && step.a == "B";
    if (!down && !up) continue;
    // the header test
    int t = l0 + 1;
    if (t + 2 >= m || !isOp(v[t], "LD") || v[t].a != "A" || v[t].b != "B") continue;
    int exitAt = -1, k = 0, nlim = 0, ldAt = -1;
    if (down) {
      if (!(isOp(v[t + 1], "OR") && (v[t + 1].a == "B" || v[t + 1].a == "A"))) continue;
      exitAt = t + 2;
    } else {
      if (!(isOp(v[t + 1], "CP") && parseNum(v[t + 1].a, nlim)) || t + 3 >= m) continue;
      exitAt = t + 2;
      // LD B,k in front of the loop (straight line code in between that leaves B alone)
      int j = l0 - 1;
      while (j >= 0 && v[j].kind == Ins::NORMAL) {
        bool rd, wr;
        if (isOp(v[j], "LD") && v[j].a == "B") break;
        if (touchesB(v[j], rd, wr)) { j = -1; break; }
        j--;
      }
      if (j < 0 || !isOp(v[j], "LD") || v[j].a != "B" || !parseNum(v[j].b, k)) continue;
      ldAt = j;
      if (k < 0 || nlim <= k || nlim > 255) continue;
    }
    const Ins& ex = v[exitAt];
    const std::string cc = down ? "Z" : "NC";
    bool retExit = false;
    std::string X;
    if (isOp(ex, "RET") && ex.a == cc) retExit = true;
    else if (ex.kind == Ins::BRANCH && ex.op == "JP" && ex.a == cc && !ex.b.empty()) X = ex.b;
    else continue;
    // the body must leave the counter alone (count up: not even read it); no jump from outside into the middle
    bool ok = true;
    std::set<std::string> inner;
    for (int j = exitAt + 1; j < m - 1; j++) if (v[j].kind == Ins::LABEL) inner.insert(v[j].op);
    for (int j = exitAt + 1; ok && j < m - 1; j++) {
      bool rd, wr;
      if (touchesB(v[j], rd, wr) && (wr || up)) ok = false;
    }
    if (!ok) continue;
    for (int j = 0; ok && j < n; j++) if (v[j].kind == Ins::BRANCH && inner.count(v[j].b) && (j <= l0 || j >= m)) ok = false;
    if (!ok) continue;
    // what comes after the latch: only labels, X among them (or, for a RET exit, nothing is entered by falling through)
    int after = m + 1;
    if (!retExit) {
      bool hit = false;
      while (after < n && v[after].kind == Ins::LABEL) { if (v[after].op == X) hit = true; after++; }
      if (!hit) continue;
    }
    // liveness at the exit: A, B and the flags must be dead
    if (!haveG) { liveness(v, retLive, g); haveG = true; }
    M liveX;
    if (retExit) liveX = retLive;
    else { auto it = g.labelAt.find(X); if (it == g.labelAt.end()) continue; liveX = g.out[it->second]; }
    if (liveX & (rA | rB | FLG)) continue;
    if (g.out[exitAt] & (rA | FLG)) continue;                      // the body starts with A / flags the header made (a DJNZ loop does not make them again)
    // rewrite
    std::vector<Ins> out(v.begin(), v.begin() + l0);
    if (down) {
      out.push_back(v[t]); out.push_back(v[t + 1]); out.push_back(v[exitAt]);        // the guard: zero iterations
    } else {
      out[ldAt].b = std::to_string(nlim - k);                                         // LD B,k becomes LD B,n-k
    }
    out.push_back(v[l0]);
    out.insert(out.end(), v.begin() + exitAt + 1, v.begin() + m - 1);
    Ins dj; dj.kind = Ins::BRANCH; dj.op = "DJNZ"; dj.b = L; dj.lvl = v[m].lvl; out.push_back(dj);
    if (retExit) { Ins r; r.op = "RET"; r.lvl = v[m].lvl; out.push_back(r); }
    out.insert(out.end(), v.begin() + m + 1, v.end());
    v.swap(out);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------- pass 6: frame slots
//   The frame is addressed through IX only by `LD r,(IX+d)`, `LD (IX+d),r|n`, `INC (IX+d)` ... unless its address leaks
//   (`PUSH IX` as a value, as in `&local`). When it does not leak, the slots are private to the function, so
//     * a store to a slot nothing reads afterwards is dead (a parameter that was spilled and never needed again)
//     * a frame with no slot access left goes away together with its prologue and epilogue
//   Only functions with the standard prologue `PUSH IX / LD IX,-n / ADD IX,SP / LD SP,IX` are looked at.
enum SlotKind { SLOT_NONE = 0, SLOT_ACCESS = 1, SLOT_LEAK = 2 };

// classifies an instruction that names IX; key = the slot operand, rd / wr = what it does to the slot
inline int slotAccess(const Ins& c, std::string& key, bool& rd, bool& wr) {
  if (c.a.find("IX") == std::string::npos && c.b.find("IX") == std::string::npos) return SLOT_NONE;
  const Opd a = parseOpd(c.a), b = parseOpd(c.b);
  const std::string& o = c.op;
  rd = wr = false;
  auto take = [&](const std::string& k, bool r, bool w) { key = k; rd = r; wr = w; return SLOT_ACCESS; };
  if (o == "LD") {
    if (a.k == Opd::IDX && b.k != Opd::IDX && b.k != Opd::SPEC && b.k != Opd::R16 && c.b.find("IX") == std::string::npos) return take(c.a, false, true);
    if (b.k == Opd::IDX && a.k == Opd::R8) return take(c.b, true, false);
    return SLOT_LEAK;
  }
  if ((o == "INC" || o == "DEC") && a.k == Opd::IDX) return take(c.a, true, true);
  if ((o == "ADD" || o == "ADC" || o == "SBC") && c.a == "A" && b.k == Opd::IDX) return take(c.b, true, false);
  if ((o == "SUB" || o == "AND" || o == "OR" || o == "XOR" || o == "CP") && a.k == Opd::IDX) return take(c.a, true, false);
  if ((o == "RLC" || o == "RRC" || o == "RL" || o == "RR" || o == "SLA" || o == "SRA" || o == "SRL" || o == "SLL") && a.k == Opd::IDX) return take(c.a, true, true);
  if (o == "BIT" && b.k == Opd::IDX) return take(c.b, true, false);
  if ((o == "SET" || o == "RES") && b.k == Opd::IDX) return take(c.b, true, true);
  return SLOT_LEAK;
}

inline bool frames(std::vector<Ins>& v, M retLive) {
  const int n = (int)v.size();
  int p = -1;
  for (int i = 0; i + 3 < n; i++) {
    if (isOp(v[i], "PUSH") && v[i].a == "IX" && isOp(v[i + 1], "LD") && v[i + 1].a == "IX" && isOp(v[i + 2], "ADD") && v[i + 2].a == "IX" && v[i + 2].b == "SP" &&
        isOp(v[i + 3], "LD") && v[i + 3].a == "SP" && v[i + 3].b == "IX") { p = i; break; }
  }
  if (p < 0) return false;
  int fr = 0;
  { int x; if (!parseNum(v[p + 1].b, x)) return false; fr = (65536 - (x & 0xFFFF)) & 0xFFFF; }
  if (fr <= 0 || fr > 0x400) return false;

  // the epilogue: the single POP IX, with the stack release in front of it
  int e = -1;
  for (int i = 0; i < n; i++) if (isOp(v[i], "POP") && v[i].a == "IX") { if (e >= 0) return false; e = i; }
  std::set<int> structural{p, p + 1, p + 2, p + 3};
  bool canDrop = false;
  if (e > p + 3) {
    int k = e - 1;
    bool ok = true;
    std::vector<int> idx;
    if (fr <= 8) {
      if (fr & 1) { if (k >= 0 && isOp(v[k], "INC") && v[k].a == "SP") { idx.push_back(k); k--; } else ok = false; }
      for (int j = 0; ok && j < fr / 2; j++) { if (k >= 0 && isOp(v[k], "POP") && v[k].a == "BC") { idx.push_back(k); k--; } else ok = false; }
    } else {
      if (k >= 2 && isOp(v[k], "LD") && v[k].a == "SP" && v[k].b == "IX" && isOp(v[k - 1], "ADD") && v[k - 1].a == "IX" && v[k - 1].b == "SP" && isOp(v[k - 2], "LD") && v[k - 2].a == "IX") { idx = {k, k - 1, k - 2}; }
      else ok = false;
    }
    if (ok) { canDrop = true; for (int i : idx) structural.insert(i); structural.insert(e); }
  }

  // every other mention of IX must be a slot access
  std::map<std::string, int> slotId;
  std::vector<int> kind(n, SLOT_NONE), id(n, -1);
  std::vector<char> rdv(n, 0), wrv(n, 0);
  int accesses = 0;
  for (int i = 0; i < n; i++) {
    if (v[i].kind == Ins::RAW) { if (!rawSafe(v[i])) return false; continue; }      // a black box (it clobbers everything)
    if (v[i].kind != Ins::NORMAL || structural.count(i)) continue;
    std::string key; bool rd, wr;
    int k = slotAccess(v[i], key, rd, wr);
    if (k == SLOT_LEAK) return false;
    if (k == SLOT_ACCESS) {
      auto it = slotId.find(key);
      if (it == slotId.end()) it = slotId.emplace(key, (int)slotId.size()).first;
      kind[i] = k; id[i] = it->second; rdv[i] = rd; wrv[i] = wr; accesses++;
    }
  }
  if (!structural.count(e) && e >= 0) return false;                      // a POP IX we do not understand
  if (slotId.size() > 256) return false;

  bool changed = false;
  if (accesses) {
    Graph g;
    liveness(v, retLive, g);
    using Set = std::bitset<256>;
    std::vector<Set> in(n), out(n);
    bool again = true;
    for (int rounds = 0; again && rounds < 200; rounds++) {
      again = false;
      for (int i = n - 1; i >= 0; i--) {
        Set o;
        for (int s : g.succ[i]) o |= in[s];
        Set ni = o;
        if (kind[i] == SLOT_ACCESS) { if (wrv[i] && !rdv[i]) ni.reset(id[i]); if (rdv[i]) ni.set(id[i]); }
        if (o != out[i] || ni != in[i]) { out[i] = o; in[i] = ni; again = true; }
      }
    }
    std::vector<Ins> o;
    for (int i = 0; i < n; i++) {
      if (kind[i] == SLOT_ACCESS && wrv[i] && !rdv[i] && !out[i].test(id[i])) { changed = true; accesses--; continue; }       // dead store
      o.push_back(v[i]);
    }
    if (changed) { v.swap(o); return true; }

    // ---- slots -> registers. A slot lives in B / C / D / E for as long as it is live when nothing else in the function
    //      needs that register there (no other value waiting in it, nothing that destroys it, a call destroys all).
    //      `LD A,(IX+d)` (19 T-states, 3 bytes) becomes `LD A,B` (4 T-states, 1 byte).
    const int ns = (int)slotId.size();
    std::vector<std::bitset<256>> occ(n);
    std::vector<M> clob(n, 0);
    std::vector<long> weight(ns, 0);
    std::vector<int> depth(n, 0);
    for (int i = 0; i < n; i++) {
      if (v[i].kind != Ins::BRANCH) continue;
      auto it = g.labelAt.find(v[i].b);
      if (it != g.labelAt.end() && it->second <= i) for (int j = it->second; j <= i; j++) depth[j]++;
    }
    for (int i = 0; i < n; i++) {
      occ[i] = out[i];
      if (kind[i] == SLOT_ACCESS && wrv[i]) occ[i].set(id[i]);
      const Eff& e = g.eff[i];
      clob[i] = e.unknown ? ALL : e.wr;
      if (v[i].kind == Ins::NORMAL && (v[i].op == "CALL" || v[i].op == "RST")) clob[i] |= v[i].clobKnown ? (v[i].clob & REG8) : REG8;
      if (kind[i] == SLOT_ACCESS) {                                          // T-states a register saves per execution: INC (IX+d) 23 -> 4, LD (IX+d),n 19 -> 7, the rest 19 -> 4
        const long sav = (v[i].op == "INC" || v[i].op == "DEC") ? 19 : (v[i].op == "LD" && parseOpd(v[i].b).k == Opd::IMM) ? 12 : 15;
        weight[id[i]] += sav << (3 * std::min(depth[i], 4));
      }
    }
    static const char* rn[4] = {"B", "C", "D", "E"};
    static const M rm[4] = {rB, rC, rD, rE};
    std::vector<int> assigned(ns, -1);
    bool any = false;
    // can slot s live in register r (index into rn) for as long as it is occupied, next to what `as` holds already?
    auto fits = [&](const std::vector<int>& as, int s, int r) {
      for (int i = 0; i < n; i++) {
        if (!occ[i].test(s)) continue;
        if ((g.out[i] | clob[i]) & rm[r]) return false;
        for (int t = 0; t < ns; t++) if (as[t] == r && occ[i].test(t)) return false;
      }
      return true;
    };

    // ---- 16 bit values. The two bytes of a variable (IX+d, IX+d+1) that are loaded / stored together as L,H / E,D / C,B go to the two halves of
    //      ONE pair, the low byte in C (E), the high byte in B (D): then the pair is a real BC (DE) and ADD HL,BC, INC BC ... work on it.
    //      (Two bytes put into B and C one by one come out as "B = low", which no 16 bit instruction can use.)
    auto offOf = [](const std::string& key) { size_t p = key.find("IX+"); return p == std::string::npos ? -1 : atoi(key.c_str() + p + 3); };
    std::map<int, int> slotOfOff;                                        // frame offset -> slot id
    for (auto& kv : slotId) { int o = offOf(kv.first); if (o >= 0) slotOfOff[o] = kv.second; }
    std::vector<std::pair<int, int>> pairs;                              // (low slot, high slot)
    {
      std::set<std::pair<int, int>> seenPair;
      auto idxName = [](int off) { return "(IX+" + std::to_string(off) + ")"; };
      for (int i = 0; i + 1 < n; i++) {
        if (kind[i] != SLOT_ACCESS || kind[i + 1] != SLOT_ACCESS || v[i].op != "LD" || v[i + 1].op != "LD") continue;
        static const char* lo3[3] = {"L", "E", "C"}, *hi3[3] = {"H", "D", "B"};
        for (int q = 0; q < 3; q++) {
          bool ld = v[i].a == lo3[q] && v[i + 1].a == hi3[q] && offOf(v[i].b) >= 0 && v[i + 1].b == idxName(offOf(v[i].b) + 1);
          bool st = v[i].b == lo3[q] && v[i + 1].b == hi3[q] && offOf(v[i].a) >= 0 && v[i + 1].a == idxName(offOf(v[i].a) + 1);
          if (!ld && !st) continue;
          int off = offOf(ld ? v[i].b : v[i].a);
          auto lo = slotOfOff.find(off), hi = slotOfOff.find(off + 1);
          if (lo != slotOfOff.end() && hi != slotOfOff.end() && seenPair.insert({lo->second, hi->second}).second) pairs.push_back({lo->second, hi->second});
        }
      }
    }
    std::vector<char> inPair(ns, 0);
    for (auto& pr : pairs) { if (inPair[pr.first] || inPair[pr.second]) { pr.first = pr.second = -1; continue; } inPair[pr.first] = inPair[pr.second] = 1; }
    // allocation units: a pair or a single slot, the most valuable first. Two bytes that cannot be a BC / DE pair together may still take
    // one register each, so the allocation runs twice, with and without pairs, and the one that saves more T-states wins (a tie: the pairs,
    // because ADD HL,BC / INC BC ... exist for them)
    struct Unit { int lo, hi; long w; };
    auto allocate = [&](bool usePairs, std::vector<int>& as) {
      std::vector<Unit> units;
      if (usePairs) for (auto& pr : pairs) if (pr.first >= 0) units.push_back({pr.first, pr.second, weight[pr.first] + weight[pr.second]});
      for (int k = 0; k < ns; k++) if (!(usePairs && inPair[k])) units.push_back({k, -1, weight[k]});
      std::stable_sort(units.begin(), units.end(), [](const Unit& x, const Unit& y) { return x.w > y.w; });
      for (const Unit& u : units) {
        if (u.w == 0) continue;
        if (u.hi >= 0 && as[u.lo] < 0 && as[u.hi] < 0) {
          // BC: low in C (1), high in B (0);  DE: low in E (3), high in D (2)
          static const int cand[2][2] = {{1, 0}, {3, 2}};
          bool done = false;
          for (auto& cd : cand) {
            if (!fits(as, u.lo, cd[0]) || !fits(as, u.hi, cd[1])) continue;
            as[u.lo] = cd[0]; as[u.hi] = cd[1]; done = true;
            break;
          }
          if (done) continue;
        }
        for (int s : {u.lo, u.hi}) {                                         // one at a time
          if (s < 0 || weight[s] == 0) continue;
          for (int r = 0; r < 4 && as[s] < 0; r++)
            if (fits(as, s, r)) as[s] = r;
        }
      }
      long total = 0;
      for (int k = 0; k < ns; k++) if (as[k] >= 0) total += weight[k];
      return total;
    };
    // A counter that is only stepped by one INC / DEC and tested against a constant (or zero) can run as DJNZ when it lives in B (djnzLoops):
    // that saves about 20 T-states a round, so B is tried for the best such slot first and the result is compared with the plain allocation.
    int djSlot = -1;
    long djBonus = 0;
    for (int sl = 0; sl < ns; sl++) {
      int steps = 0, depthStep = 0;
      bool cand = true;
      for (int i = 0; i < n && cand; i++) {
        if (kind[i] != SLOT_ACCESS || id[i] != sl) continue;
        const Ins& c = v[i];
        if ((c.op == "INC" || c.op == "DEC") && parseOpd(c.a).k == Opd::IDX) { steps++; depthStep = depth[i]; }
        else if (c.op == "LD" && c.a == "A" && i + 1 < n && ((isOp(v[i + 1], "CP") && parseOpd(v[i + 1].a).k == Opd::IMM) || (isOp(v[i + 1], "OR") && v[i + 1].a == "A"))) {}
        else if (c.op == "LD" && parseOpd(c.a).k == Opd::IDX && parseOpd(c.b).k == Opd::IMM) {}
        else cand = false;
      }
      long bonus = 20L << (3 * std::min(depthStep, 4));
      if (cand && steps == 1 && depthStep > 0 && bonus > djBonus) { djSlot = sl; djBonus = bonus; }
    }
    std::vector<int> bestAs(ns, -1);
    long bestTotal = -1;
    for (int vp = 0; vp < 2; vp++) {
      if (vp == 0 && pairs.empty()) continue;
      for (int vf = 0; vf < 2; vf++) {
        if (vf == 0 && djSlot < 0) continue;
        std::vector<int> as(ns, -1);
        if (vf == 0 && fits(as, djSlot, 0)) as[djSlot] = 0;
        long tot = allocate(vp == 0, as);
        if (djSlot >= 0 && as[djSlot] == 0) tot += djBonus;
        if (tot > bestTotal) { bestTotal = tot; bestAs = as; }
      }
    }
    assigned = bestAs;
    for (int k = 0; k < ns; k++) if (assigned[k] >= 0) any = true;
    if (any) {
      std::vector<std::string> keyOf(ns);
      for (auto& kv : slotId) keyOf[kv.second] = kv.first;
      std::vector<Ins> o2;
      for (int i = 0; i < n; i++) {
        Ins c = v[i];
        if (kind[i] == SLOT_ACCESS && assigned[id[i]] >= 0) {
          const std::string R = rn[assigned[id[i]]];
          if (c.a == keyOf[id[i]]) c.a = R; else if (c.b == keyOf[id[i]]) c.b = R;
          if (c.op == "LD" && c.a == c.b) continue;                            // LD B,B
        }
        o2.push_back(c);
      }
      v.swap(o2);
      return true;
    }
  }
  if (accesses == 0 && canDrop) {
    std::vector<Ins> o;
    for (int i = 0; i < n; i++) if (!structural.count(i)) o.push_back(v[i]);
    v.swap(o);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------- what a function destroys
/** the registers (A B C D E H L = bits 0..6, IY = IYB) the instructions may change, callees included (their `clob`); a black box destroys all */
inline M written(const std::vector<Ins>& v) {
  M m = 0;
  for (const Ins& c : v) {
    if (c.kind == Ins::LABEL) continue;
    if (c.kind == Ins::RAW) return REG8 | IYB;
    if (c.kind == Ins::BRANCH) { if (c.op == "DJNZ") m |= rB; continue; }
    const std::string& o = c.op;
    if (o == "JP" && c.a == "(HL)" && c.b.empty()) { m |= rH | rL; continue; }                                          // a switch table jump stays in the function
    if (o == "CALL" || o == "RST" || o == "JP") { if (!c.clobKnown) return REG8 | IYB; m |= c.clob; continue; }       // JP: a tail call
    if (o == "LDIR" || o == "LDDR" || o == "LDI" || o == "LDD") { m |= rB | rC | rD | rE | rH | rL; continue; }
    if (o == "CPIR" || o == "CPDR" || o == "CPI" || o == "CPD") { m |= rA | rB | rC | rH | rL; continue; }
    Eff e = effects(c);
    if (e.unknown) return REG8 | IYB;
    m |= e.wr & REG8;
    if (c.a.find("IY") != std::string::npos || c.b.find("IY") != std::string::npos) m |= IYB;
  }
  return m;
}

// ---------------------------------------------------------------------------------------------- driver
inline void run(std::vector<Ins>& v, int level, int fnLevel, M retLive, bool frameOk = false) {
  if (level < 1 || !optimisable(v)) return;
  Timing::Scope timeRun("optimiser");
  auto pass = [&](const char* name, auto f) { Timing::Scope t(name); return f(); };
  // every pass makes one rewrite and returns, so a long function needs about one round per rewrite
  const int maxRounds = 64 + 4 * (int)v.size();
  // --opt-report: which pass changed the cost by how much (measured at the moment the pass fired, so a later pass sees what the earlier ones left)
  const bool at = Report::on() && Report::st().attribute;
  int pB = 0, pT = 0;
  if (at) pT = weighted(v, &pB);
  auto fired = [&](const char* name) { if (!at) return; int b = 0; const int t = weighted(v, &b); Report::pass(name, (long)t - pT, (long)b - pB); pT = t; pB = b; };
  for (int round = 0; round < maxRounds; round++) {
    bool ch = false;
    if (pass("value tracking", [&] { return knownValues(v); })) { ch = true; fired("value tracking"); }
    if (pass("rewrite rules", [&] { return rewrites(v, retLive, level, fnLevel); })) { ch = true; fired("rewrite rules"); }
    if (pass("dead instructions", [&] { return deadInstructions(v, retLive); })) { ch = true; fired("dead instructions"); }
    if (pass("branch clean-up", [&] { return branches(v); })) { ch = true; fired("branch clean-up"); }
    if (frameOk && !ch && pass("frame slots to registers", [&] { return frames(v, retLive); })) { ch = true; fired("frame slots to registers"); }
    if (level >= 2 && !ch && pass("DJNZ loops", [&] { return djnzLoops(v, fnLevel, retLive); })) { ch = true; fired("DJNZ loops"); }
    if (level >= 2 && !ch && pass("pair in HL", [&] { return pairInHL(v, fnLevel, retLive); })) { ch = true; fired("pair in HL"); }
    if (level >= 3 && !ch && pass("loop inversion", [&] { return invertLoops(v, fnLevel, retLive); })) { ch = true; fired("loop inversion"); }
    if (!ch) break;
    { Timing::Scope t("peephole"); peephole(v); }
    if (at) { int b = 0; const int t = weighted(v, &b); if (t != pT || b != pB) { Report::pass("peephole", (long)t - pT, (long)b - pB); pT = t; pB = b; } }
  }
}

}  // namespace Opt
}  // namespace Zazy
