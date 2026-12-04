#pragma once
#include <bitset>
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

inline Eff effects(const Ins& c) {
  Eff e;
  if (c.kind == Ins::LABEL) return e;
  if (c.kind == Ins::RAW) { e.unknown = true; e.side = true; e.rd = ALL; return e; }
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
    if (a.k == Opd::SPEC) { e.side = true; return e; }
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
    if (c.a == "IX" || c.a == "IY") { e.side = true; e.rd = b.regs; e.wr = fC | fH; return e; }
    return unknown();
  }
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
  if (o == "JP") { e.side = true; e.rd = ALL; return e; }
  if (o == "DI" || o == "EI" || o == "HALT") { e.side = true; return e; }
  return unknown();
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

/** a function with raw asm (or labels we cannot see) is left alone */
inline bool optimisable(const std::vector<Ins>& v) {
  for (auto& c : v) if (c.kind == Ins::RAW) return false;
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

// ---------------------------------------------------------------------------------------------- pass 2: known values
struct Known {
  std::string r[7];                              // A B C D E H L: token naming the value, "" = unknown
  std::map<std::string, std::string> slot;       // "(IX+3)" -> token
  int next = 1;
  std::string fresh() { return "t" + std::to_string(next++); }
  void clearAll() { for (auto& s : r) s.clear(); slot.clear(); }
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

inline bool knownValues(std::vector<Ins>& v) {
  Known k;
  std::vector<Ins> o;
  bool changed = false;
  for (size_t i = 0; i < v.size(); i++) {
    Ins c = v[i];
    if (c.kind == Ins::LABEL) { k.clearAll(); o.push_back(c); continue; }
    if (c.kind == Ins::BRANCH) { if (c.op == "DJNZ") k.r[1].clear(); o.push_back(c); if (c.a.empty() && c.op != "DJNZ") k.clearAll(); continue; }
    if (c.kind == Ins::RAW) { k.clearAll(); o.push_back(c); continue; }
    if (c.op == "RET" || c.op == "JP") { k.clearAll(); o.push_back(c); continue; }

    Eff e = effects(c);
    Opd a = parseOpd(c.a), b = parseOpd(c.b);

    if (c.op == "LD" && a.k == Opd::R8) {
      int d = a.r8;
      if (b.k == Opd::R8) {                                           // LD r,s
        int s = b.r8;
        if (!k.r[d].empty() && k.r[d] == k.r[s]) { changed = true; continue; }
        std::string t = k.tokenOf(s);
        k.r[d] = t; o.push_back(c); continue;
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
      else if (hi >= 0) { k.r[hi].clear(); k.r[hi + 1].clear(); }
      o.push_back(c); continue;
    }
    if (c.op == "EX" && c.a == "DE" && c.b == "HL") { std::swap(k.r[3], k.r[5]); std::swap(k.r[4], k.r[6]); o.push_back(c); continue; }

    // everything else: forget what it writes
    if (e.unknown || c.op == "CALL" || c.op == "RST") { k.clearAll(); o.push_back(c); continue; }
    for (int r = 0; r < 7; r++) if (e.wr & bitOf(r)) k.r[r].clear();
    if (e.memWr) {
      if (isIndexed(a)) k.slot.erase(c.a);
      else if (isIndexed(b)) k.slot.erase(c.b);
      else if (a.k == Opd::MEM || b.k == Opd::MEM) {}                       // a global, never a frame slot
      else k.slot.clear();                                                   // through a pointer
    }
    o.push_back(c);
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

// ---------------------------------------------------------------------------------------------- pass 5: loop inversion (-O2)
//   L: T ; Jcc X ; B ; JP L ; X:      ->      JP L ; Lb: B ; L: T ; Jncc Lb ; X:
inline bool invertLoops(std::vector<Ins>& v, int fnLevel) {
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
    Ins entry; entry.kind = Ins::BRANCH; entry.op = "JP"; entry.b = L; out.push_back(entry);
    Ins lb; lb.kind = Ins::LABEL; lb.op = Lb; out.push_back(lb);
    out.insert(out.end(), v.begin() + k + 1, v.begin() + e);                // body
    out.push_back(v[l0]);                                                    // L: (continue / entry target)
    out.insert(out.end(), T.begin(), T.end());
    Ins back = test; back.a = invCond(test.a); back.b = Lb; out.push_back(back);
    out.insert(out.end(), v.begin() + e + 1, v.end());                      // labels X ... and the rest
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
    if (v[i].kind == Ins::RAW) return false;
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
      if (v[i].kind == Ins::NORMAL && (v[i].op == "CALL" || v[i].op == "RST")) clob[i] |= REG8;
      if (kind[i] == SLOT_ACCESS) weight[id[i]] += 1L << (3 * std::min(depth[i], 4));
    }
    std::vector<int> order(ns);
    for (int k = 0; k < ns; k++) order[k] = k;
    std::sort(order.begin(), order.end(), [&](int x, int y) { return weight[x] > weight[y]; });
    static const char* rn[4] = {"B", "C", "D", "E"};
    static const M rm[4] = {rB, rC, rD, rE};
    std::vector<int> assigned(ns, -1);
    bool any = false;
    for (int s : order) {
      if (weight[s] == 0) continue;
      for (int r = 0; r < 4 && assigned[s] < 0; r++) {
        bool ok = true;
        for (int i = 0; ok && i < n; i++) {
          if (!occ[i].test(s)) continue;
          if ((g.out[i] | clob[i]) & rm[r]) ok = false;
          else for (int t = 0; t < ns; t++) if (assigned[t] == r && occ[i].test(t)) { ok = false; break; }
        }
        if (ok) { assigned[s] = r; any = true; }
      }
    }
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

// ---------------------------------------------------------------------------------------------- driver
inline void run(std::vector<Ins>& v, int level, int fnLevel, M retLive, bool frameOk = false) {
  if (level < 1 || !optimisable(v)) return;
  // every pass makes one rewrite and returns, so a long function needs about one round per rewrite
  const int maxRounds = 64 + 4 * (int)v.size();
  for (int round = 0; round < maxRounds; round++) {
    bool ch = false;
    ch |= knownValues(v);
    ch |= rewrites(v, retLive, level, fnLevel);
    ch |= deadInstructions(v, retLive);
    ch |= branches(v);
    if (frameOk && !ch) ch |= frames(v, retLive);
    if (level >= 3 && !ch) ch |= invertLoops(v, fnLevel);
    if (!ch) break;
    peephole(v);
  }
}

}  // namespace Opt
}  // namespace Zazy
