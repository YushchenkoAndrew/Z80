#pragma once
#include <functional>
#include "../Semantic.h"
#include "Ins.h"
#include "Opt.h"
#include "Runtime.h"
#include <regex>

namespace Zazy {

/**
 * Z80 code generator.
 *
 * Model: an 8 bit value lives in reg A, a 16 bit value in reg HL ("the accumulator"). A second
 * operand is brought into reg E / reg DE. Variables are addressed absolutely (globals) or
 * through reg IX (locals and spilled parameters, positive offsets only, IX = SP after the
 * prologue). Everything the accumulator model cannot hold is pushed.
 *
 * Calls: arg 1 / 2 / 3 go to A,E,C (8 bit) or HL,DE,BC (16 bit), the result comes back in A / HL,
 * every register but IX is destroyed. `extern` functions with an asm("...") binding use the
 * registers their hand written routine expects instead.
 */
class Codegen {
public:
  struct Options {
    bool bare = false;                     // no Init.z80, own tiny reset code (used by the tests)
    bool comments = true;
    std::string initPath = "lib/INIT.z80"; // INCLUDE path of the Init.z80 in init mode
    std::string floatPath = "lib/MATH.z80";      // INCLUDE path of MATH.z80, added (with the DEFINEs of what the code calls) when the program uses floats or calls its routines
    bool handMath = false;                       // --hand-math: prefer the routines of Math.z80 over the built in (faster) ones
    std::string mathPath = "src/lib/Math.z80"; // INCLUDE path of Math.z80 (@MUL16x8 / @DIV8 / @DIV16x8), added when the generated code calls them
    uint32_t dataBase = 0x8000;            // where global variables live when they are not allocated from the heap
    int heap = -1;                         // the globals are allocated with _MALLOC at start up (@ZZ_INIT): -1 = yes unless --bare / --data-base, 0 = no, 1 = yes
    std::string source = "";               // shown in the header
    std::string* map = nullptr;            // --map: where the memory report is written to (null = none)
    int optLevel = 0;                      // 0 = as written, 1 = small (compact runtime), 2 = same optimiser with the unrolled runtime, 3 = fastest (a function can override it: #pragma optimize)
  };

  Codegen(Semantic& s, const Options& o): sema(s), opt(o) {}


  std::string generate(std::vector<stmt_t>& prog, const std::vector<std::string>& asmIncludes);

private:
  Semantic& sema;
  Options opt;

  std::string out;
  std::vector<Ins> code;
  std::set<std::string> rt;                // used runtime routines
  FuncInfo* fn = nullptr;
  std::string fnBase;
  int lblSeq = 0;
  std::string retLabel;
  std::vector<std::string> breakL, contL;
  std::map<Stmt::Case*, std::string> caseLabel;
  bool needInit = false;
  bool needMem = false;                          // some global needs RAM (not all of them live in registers)
  bool regShadow = false;                        // a variable lives in BC' DE' HL' or a half of them: every access is EXX .. EXX
  bool regIY = false;                            // a variable lives in IY / IYH / IYL (#pragma reg): nothing may use that register
  bool useHeap = false;                          // see Options::heap
  bool hasSetup = false, hasMain = false;

  // ======================================================================== small helpers
  template <class T, class B> static T* as(B* p) { return dynamic_cast<T*>(p); }

  static std::string hex8(int v) { char b[16]; snprintf(b, sizeof b, "0x%02X", v & 0xFF); return b; }
  static std::string hex16(int v) { char b[16]; snprintf(b, sizeof b, "0x%04X", v & 0xFFFF); return b; }
  static std::string n8(int v) { v &= 0xFF; return v < 10 ? std::to_string(v) : hex8(v); }
  static std::string n16(int v) { v &= 0xFFFF; return v < 10 ? std::to_string(v) : v < 256 ? hex8(v) : hex16(v); }
  static std::string idx(int off) { return "(IX+" + std::to_string(off) + ")"; }
  static int W(const Type* t) { return t->isScalar() ? (int)t->width() : 0; }

  bool volMode = false;                  // generating an access to a volatile object: every instruction is marked (Ins::vol)
  struct VolScope {
    Codegen& c; bool prev;
    VolScope(Codegen& cg, bool on) : c(cg), prev(cg.volMode) { if (on) c.volMode = true; }
    ~VolScope() { c.volMode = prev; }
  };
  static bool isVolAccess(Expression* e) {       // an lvalue of a volatile object, or an assignment / ++ / -- of one
    while (auto* g = dynamic_cast<Expr::Group*>(e)) e = g->e.get();
    if (auto* a = dynamic_cast<Expr::Assign*>(e)) return isVolAccess(a->target.get());
    if (auto* s = dynamic_cast<Expr::Suffix*>(e)) return isVolAccess(s->e.get());
    if (auto* u = dynamic_cast<Expr::Unary*>(e)) { if (u->op == OP_INC || u->op == OP_DEC) return isVolAccess(u->e.get()); if (u->op != STAR) return false; }
    else if (!dynamic_cast<Expr::Var*>(e) && !dynamic_cast<Expr::Index*>(e) && !dynamic_cast<Expr::Field*>(e)) return false;
    return Types::isVolatileObj(e->ty);
  }
  void I(const std::string& op, const std::string& a = "", const std::string& b = "", const std::string& c = "") {
    Ins i; i.op = op; i.a = a; i.b = b; if (opt.comments) i.cmt = c; i.lvl = (int8_t)stmtLvl; i.vol = volMode;
    code.push_back(i);
  }
  void L(const std::string& name) { Ins i; i.kind = Ins::LABEL; i.op = name; i.lvl = (int8_t)stmtLvl; code.push_back(i); }
  void J(const std::string& cc, const std::string& target) { Ins i; i.kind = Ins::BRANCH; i.op = "JP"; i.a = cc; i.b = target; i.lvl = (int8_t)stmtLvl; code.push_back(i); }
  void DJ(const std::string& target) { Ins i; i.kind = Ins::BRANCH; i.op = "DJNZ"; i.b = target; i.lvl = (int8_t)stmtLvl; code.push_back(i); }
  void RAW(const std::string& t) { Ins i; i.kind = Ins::RAW; i.op = t; code.push_back(i); }
  std::string newL(const char* tag = "L") { return "@" + fnBase + "__" + tag + std::to_string(lblSeq++); }

  [[noreturn]] void internal(const std::string& msg) { throw std::runtime_error("internal compiler error: " + msg); }

  // ======================================================================== places
  struct Place {
    enum K { NONE, ABS, FRAME, REGV, IDY } k = NONE;
    std::string base;      // ABS: label, empty for an absolute address; REGV / IDY: the register ("~IY", see regName)
    int off = 0;           // FRAME: (IX+off)   IDY: (IY+off), the object is where the pointer in IY points to
  };

  // `#pragma reg`: a variable that lives in IY / IYH / IYL. Its register is spelled with a leading '~' while the code is
  // optimised: the optimiser does not know the name, so it treats every use as "unknown" (safe), and flushCode() writes the real name
  static std::string regName(const Symbol* s) { return "~" + s->reg; }
  static bool isShadow(const std::string& r) { return !r.empty() && r.back() == '\''; }          // BC' DE' HL' B' C' D' E' H' L'
  static bool shadowOpd(const std::string& o) { return o.size() >= 3 && o[0] == '~' && o.back() == '\''; }
  static bool idxd(const Place& p) { return p.k == Place::FRAME || p.k == Place::IDY; }       // addressed as (reg+d)
  static std::string slot(const Place& p, int extra = 0) {
    int o = p.off + extra;
    if (p.k == Place::IDY) return "(" + p.base + (o < 0 ? "-" + std::to_string(-o) : "+" + std::to_string(o)) + ")";
    return idx(o);
  }
  // a pointer that lives in register IY: `blk` in `blk->next`, `*blk`, `blk[2]`
  bool iyPtr(Expression* e) {
    e = strip(stripGroup(e));
    auto* v = as<Expr::Var>(e);
    return v && v->sym && v->sym->kind == Symbol::GLOBAL && v->sym->reg == "IY";
  }
  static bool dispFits(int off, uint32_t size) { return off >= 0 && off + (int)std::max<uint32_t>(1, size) - 1 <= 127; }       // (IY+d), d >= 0 like the frame

  static std::string absText(const Place& p, int extra = 0) {
    int o = p.off + extra;
    if (p.base.empty()) return hex16(o);
    if (!o) return p.base;
    return p.base + "+" + std::to_string(o);
  }

  Expression* strip(Expression* e) {
    for (;;) {
      if (auto* g = as<Expr::Group>(e)) { e = g->e.get(); continue; }
      if (auto* c = as<Expr::Cast>(e)) {
        if (!c->isConst && c->e->ty->isScalar() && c->ty->isScalar() && !c->e->ty->isFloat() && !c->ty->isFloat() && W(c->ty) == W(c->e->ty)) { e = c->e.get(); continue; }
      }
      return e;
    }
  }

  bool staticPlace(Expression* e, Place& p, bool limit = true) {
    e = stripGroup(e);
    if (auto* v = as<Expr::Var>(e)) {
      Symbol* s = v->sym;
      if (!s) return false;
      if (s->kind == Symbol::GLOBAL && !s->reg.empty()) { p.k = Place::REGV; p.base = regName(s); p.off = 0; return true; }
      if (s->kind == Symbol::GLOBAL) {
        p.k = Place::ABS;
        if (s->hasAddr) { p.base = ""; p.off = (int)s->addr; } else { p.base = s->label; p.off = 0; }
        return true;
      }
      if (s->kind == Symbol::LOCAL || s->kind == Symbol::PARAM) {
        p.k = Place::FRAME; p.off = s->off;
        return !(limit && p.off + (int)e->ty->size() > 128);
      }
      return false;
    }
    if (auto* u = as<Expr::Unary>(e); u && u->op == STAR) {            // *blk  with blk in IY
      if (!iyPtr(u->e.get())) return false;
      p.k = Place::IDY; p.base = "~IY"; p.off = 0;
      return !limit || dispFits(p.off, e->ty->size());
    }
    if (auto* f = as<Expr::Field>(e)) {
      if (f->arrow) {                                                   // blk->field  with blk in IY
        if (!iyPtr(f->base.get())) return false;
        p.k = Place::IDY; p.base = "~IY"; p.off = (int)f->member->offset;
        return !limit || dispFits(p.off, e->ty->size());
      }
      if (!staticPlace(f->base.get(), p, false)) return false;
      p.off += (int)f->member->offset;
      return !(limit && p.k == Place::FRAME && p.off + (int)e->ty->size() > 128) && !(limit && p.k == Place::IDY && !dispFits(p.off, e->ty->size()));
    }
    if (auto* ix = as<Expr::Index>(e)) {
      if (!ix->index->isConst) return false;
      if (iyPtr(ix->base.get())) {                                      // blk[3]  with blk in IY
        p.k = Place::IDY; p.base = "~IY"; p.off = ix->index->cv;       // Semantic scaled the index to bytes already
        return !limit || dispFits(p.off, e->ty->size());
      }
      auto* c = as<Expr::Cast>(ix->base.get());
      if (!c || !c->e->ty->isArray() || !staticPlace(c->e.get(), p, false)) return false;
      p.off += ix->index->cv;
      return !(limit && p.k == Place::FRAME && p.off + (int)e->ty->size() > 128) && !(limit && p.k == Place::IDY && !dispFits(p.off, e->ty->size()));
    }
    return false;
  }

  Expression* stripGroup(Expression* e) {
    while (auto* g = as<Expr::Group>(e)) e = g->e.get();
    return e;
  }

  // a link time constant address: &global, global array, string literal
  bool addrConst(Expression* e, std::string& text) {
    e = stripGroup(e);
    if (auto* fv = as<Expr::Var>(e)) {                       // function name: its label
      if (fv->sym && fv->sym->kind == Symbol::FUNC) { text = fv->sym->fn->label; return true; }
      return false;
    }
    if (auto* c = as<Expr::Cast>(e)) {
      if (c->e->ty->isArray()) {
        Expression* in = stripGroup(c->e.get());
        if (auto* l = as<Expr::Literal>(in)) { if (l->kind == Expr::Literal::STR) { text = "_zs" + std::to_string(l->label); return true; } }
        Place p;
        if (staticPlace(in, p, false) && p.k == Place::ABS) { text = absText(p); return true; }
        return false;
      }
      if (c->e->ty->isPtr()) return addrConst(c->e.get(), text);
      return false;
    }
    if (auto* u = as<Expr::Unary>(e)) {
      if (u->op != AMPERSAND) return false;
      Place p;
      if (staticPlace(u->e.get(), p, false) && p.k == Place::ABS) { text = absText(p); return true; }
    }
    return false;
  }

  bool simple8(Expression* e) {
    if (e->isConst) return true;
    e = strip(e);
    Place p;
    return W(e->ty) == 1 && staticPlace(e, p);
  }
  bool simple16(Expression* e) {
    if (e->isConst) return true;
    std::string t;
    if (addrConst(e, t)) return true;
    e = strip(e);
    Place p;
    return W(e->ty) == 2 && staticPlace(e, p);
  }
  bool simple(Expression* e, int w) { return w == 1 ? simple8(e) : simple16(e); }

  // ======================================================================== loads / stores
  void loadConst(int32_t v, int w) {
    if (w == 1) { v &= 0xFF; if (!v) I("XOR", "A"); else I("LD", "A", n8(v)); }
    else I("LD", "HL", n16(v));
  }

  void loadPlace(const Place& p, int w) {
    if (p.k == Place::REGV) {                    // a variable in IY / IYH / IYL
      if (w == 1) I("LD", "A", p.base);
      else { I("PUSH", p.base); I("POP", "HL"); }
      return;
    }
    if (w == 3) {                                // float_24t: A:HL, memory is HL then A
      if (idxd(p)) { I("LD", "L", slot(p)); I("LD", "H", slot(p, 1)); I("LD", "A", slot(p, 2)); }
      else { I("LD", "HL", "(" + absText(p) + ")"); I("LD", "A", "(" + absText(p, 2) + ")"); }
      return;
    }
    if (w == 1) {
      if (idxd(p)) I("LD", "A", slot(p));
      else I("LD", "A", "(" + absText(p) + ")");
    } else {
      if (idxd(p)) { I("LD", "L", slot(p)); I("LD", "H", slot(p, 1)); }
      else I("LD", "HL", "(" + absText(p) + ")");
    }
  }

  void storePlace(const Place& p, int w) {
    if (p.k == Place::REGV) {
      if (w == 1) I("LD", p.base, "A");
      else { I("PUSH", "HL"); I("POP", p.base); }
      return;
    }
    if (w == 3) {
      if (idxd(p)) { I("LD", slot(p), "L"); I("LD", slot(p, 1), "H"); I("LD", slot(p, 2), "A"); }
      else { I("LD", "(" + absText(p) + ")", "HL"); I("LD", "(" + absText(p, 2) + ")", "A"); }
      return;
    }
    if (w == 1) {
      if (idxd(p)) I("LD", slot(p), "A");
      else I("LD", "(" + absText(p) + ")", "A");
    } else {
      if (idxd(p)) { I("LD", slot(p), "L"); I("LD", slot(p, 1), "H"); }
      else I("LD", "(" + absText(p) + ")", "HL");
    }
  }

  void loadF24(double v) {
    uint32_t b = Float::toF24(v);
    I("LD", "HL", n16((int)(b & 0xFFFF)));
    if (b >> 16) I("LD", "A", n8((int)(b >> 16))); else I("XOR", "A");
  }

  void loadHL(int w) {                         // value at (HL) -> acc
    if (w == 3) { I("LD", "E", "(HL)"); I("INC", "HL"); I("LD", "D", "(HL)"); I("INC", "HL"); I("LD", "A", "(HL)"); I("EX", "DE", "HL"); }
    else if (w == 1) I("LD", "A", "(HL)");
    else I("RST", "0x20", "", "Load the word at (HL) to reg HL");
  }

  // load a 16 bit value into a register pair (HL, DE, BC) without touching anything else
  void loadPair(Expression* e, const std::string& pr) {
    VolScope vs(*this, isVolAccess(e));
    static const std::map<std::string, std::pair<std::string, std::string>> lh = {{"HL", {"L", "H"}}, {"DE", {"E", "D"}}, {"BC", {"C", "B"}}};
    if (e->isConst) { I("LD", pr, n16(e->cv)); return; }
    std::string t;
    if (addrConst(e, t)) { I("LD", pr, t); return; }
    Place p;
    if (!staticPlace(strip(e), p)) internal("loadPair on a non simple expression");
    if (p.k == Place::REGV) { I("PUSH", p.base); I("POP", pr); return; }
    if (idxd(p)) { I("LD", lh.at(pr).first, slot(p)); I("LD", lh.at(pr).second, slot(p, 1)); }
    else I("LD", pr, "(" + absText(p) + ")");
  }

  void loadDE(Expression* e) { loadPair(e, "DE"); }

  // operand of an 8 bit ALU instruction; may emit LD HL,addr first
  std::string operand8(Expression* e) {
    VolScope vs(*this, isVolAccess(e));
    if (e->isConst) return n8(e->cv);
    Place p;
    if (!staticPlace(strip(e), p)) internal("operand8 on a non simple expression");
    if (p.k == Place::REGV) return p.base;                    // ADD A,IYL
    if (idxd(p)) return slot(p);
    I("LD", "HL", absText(p));
    return "(HL)";
  }

  // LD reg, <a simple 8 bit value> into a register other than A; a variable in a shadow register is read through A (A and the flags are kept)
  void ldR8(const std::string& reg, Expression* e) {
    Place p;
    if (!e->isConst && staticPlace(strip(e), p) && p.k == Place::REGV && isShadow(p.base)) {
      I("PUSH", "AF"); I("LD", "A", p.base); I("LD", reg, "A"); I("POP", "AF");
      return;
    }
    I("LD", reg, operand8(e));
  }

  void addConst(int32_t k) {                    // HL += k, clobbers DE when big
    k = (int16_t)k;
    if (k == 0) return;
    if (k > 0 && k <= 3) { for (int i = 0; i < k; i++) I("INC", "HL"); return; }
    if (k < 0 && k >= -3) { for (int i = 0; i < -k; i++) I("DEC", "HL"); return; }
    I("LD", "DE", n16(k));
    I("ADD", "HL", "DE");
  }

  void lib(const char* name) { I("CALL", std::string("@") + name); }

  // float <-> int, float_16t <-> float_24t: the routines of lib/MATH.z80 (see its header for the registers)
  void convertFloat(const Type* from, const Type* to) {
    if (from->kind == to->kind) return;
    if (to->isFloat()) {
      if (from->kind == Type::F16) { lib("F16_TO_F24"); return; }
      if (from->kind == Type::F24) { lib("F24_TO_F16"); return; }
      bool sg = from->isSigned();
      if (to->kind == Type::F24) {
        if (from->width() == 1) lib(sg ? "F24_FROM_I8" : "F24_FROM_U8");
        else lib(sg ? "F24_FROM_I16" : "F24_FROM_U16");
      } else {
        if (from->width() == 1) convert(from, sg ? Types::I16() : Types::U16());
        lib(sg ? "F16_FROM_I16" : "F16_FROM_U16");
      }
      return;
    }
    if (from->kind == Type::F16 && to->width() == 1) lib("F16_TO_F24");          // saturates to 8 bit through float_24t
    if (from->kind == Type::F16 && to->width() == 2) { lib(to->isSigned() ? "F16_TO_I16" : "F16_TO_U16"); return; }
    bool sg = to->isSigned();
    if (to->width() == 1) lib(sg ? "F24_TO_I8" : "F24_TO_U8");
    else lib(sg ? "F24_TO_I16" : "F24_TO_U16");
  }

  void convert(const Type* from, const Type* to) {
    if (from->isFloat() || to->isFloat()) { convertFloat(from, to); return; }
    int fw = from->isScalar() ? (int)from->width() : 2, tw = to->isScalar() ? (int)to->width() : 2;
    if (fw == tw || to->isVoid()) return;
    if (fw == 1) {
      if (from->isSigned()) { I("LD", "L", "A"); I("ADD", "A", "A", "Extend the sign"); I("SBC", "A", "A"); I("LD", "H", "A"); }
      else { I("LD", "L", "A"); I("LD", "H", "0"); }
    } else I("LD", "A", "L");
  }

  // ======================================================================== addresses
  void addrOfPlace(const Place& p) {
    if (p.k == Place::ABS) { I("LD", "HL", absText(p)); return; }
    if (p.k == Place::REGV) internal("address of a register variable");
    if (p.k == Place::IDY) { I("PUSH", p.base); I("POP", "HL"); addConst(p.off); return; }
    I("PUSH", "IX"); I("POP", "HL");
    addConst(p.off);
  }

  void genAddr(Expression* e) {                // HL = address of the lvalue
    e = stripGroup(e);
    Place p;
    if (staticPlace(e, p, false)) { addrOfPlace(p); return; }
    if (auto* c = as<Expr::Cast>(e)) {
      if (c->e->ty->isArray()) { genAddr(c->e.get()); return; }
    }
    if (auto* u = as<Expr::Unary>(e)) {
      if (u->op == STAR) { gen(u->e.get()); return; }
    }
    if (auto* ix = as<Expr::Index>(e)) { genIndexAddr(ix); return; }
    if (auto* f = as<Expr::Field>(e)) {
      if (f->arrow) gen(f->base.get()); else genAddr(f->base.get());
      addConst((int32_t)f->member->offset);
      return;
    }
    if (auto* l = as<Expr::Literal>(e)) {
      if (l->kind == Expr::Literal::STR) { I("LD", "HL", "_zs" + std::to_string(l->label)); return; }
    }
    internal("cannot take the address of this expression");
  }

  void genIndexAddr(Expr::Index* ix) {
    Expression* idxE = ix->index.get();
    if (idxE->isConst) { gen(ix->base.get()); addConst(idxE->cv); return; }
    if (simple16(ix->base.get())) { gen(idxE); loadDE(ix->base.get()); I("ADD", "HL", "DE"); return; }
    gen(ix->base.get());
    bool inDE = evalKeepHL(idxE);                   // HL = index
    if (!inDE) I("POP", "DE");
    I("ADD", "HL", "DE");
  }

  // ======================================================================== expressions
  void gen(Expression* e, bool discard = false) {
    VolScope vs(*this, isVolAccess(e));
    if (e->fconst && e->ty->kind == Type::F24) { loadF24(e->fv); return; }
    if (e->isConst && e->ty->isScalar()) { loadConst(e->cv, W(e->ty)); return; }

    if (auto* g = as<Expr::Group>(e)) { gen(g->e.get(), discard); return; }
    { std::string lbl; if (as<Expr::Var>(e) && addrConst(e, lbl)) { I("LD", "HL", lbl); return; } }
    if (discard && !e->ty->isScalar() && (as<Expr::Var>(e) || as<Expr::Index>(e) || as<Expr::Field>(e))) {   // `buf;` / `s.inner;` as a statement: nothing to load
      if (!as<Expr::Var>(e)) genAddr(e);                                                                      // but `a[f()];` still calls f
      return;
    }
    if (as<Expr::Var>(e) || as<Expr::Index>(e) || as<Expr::Field>(e)) { genLoad(e); return; }
    if (auto* c = as<Expr::Cast>(e)) { genCast(c); return; }
    if (auto* u = as<Expr::Unary>(e)) { genUnary(u, discard); return; }
    if (auto* s = as<Expr::Suffix>(e)) { genIncDec(s->e.get(), s->op == OP_INC, false, discard, s->ty); return; }
    if (auto* b = as<Expr::Binary>(e)) { genBinary(b); return; }
    if (auto* a = as<Expr::Assign>(e)) { genAssign(a, discard); return; }
    if (auto* t = as<Expr::Ternary>(e)) {
      std::string le = newL(), lend = newL();
      branch(t->cond.get(), le, false);
      gen(t->a.get(), discard);
      J("", lend);
      L(le);
      gen(t->b.get(), discard);
      L(lend);
      return;
    }
    if (auto* c = as<Expr::Comma>(e)) { gen(c->l.get(), true); gen(c->r.get(), discard); return; }
    if (auto* c = as<Expr::Invoke>(e)) { genCall(c); return; }
    if (auto* l = as<Expr::Literal>(e)) {
      if (l->kind == Expr::Literal::STR) { I("LD", "HL", "_zs" + std::to_string(l->label)); return; }
    }
    internal("unhandled expression");
  }

  void genLoad(Expression* e) {
    VolScope vs(*this, isVolAccess(e));
    int w = W(e->ty);
    if (!w) internal("load of a non scalar value");
    Place p;
    if (staticPlace(e, p)) { loadPlace(p, w); return; }
    genAddr(e);
    loadHL(w);
  }

  void genCast(Expr::Cast* c) {
    if (c->ty->isVoid()) { gen(c->e.get(), true); return; }
    if (c->e->ty->isArray()) {
      std::string t;
      if (addrConst(c, t)) I("LD", "HL", t);
      else genAddr(c->e.get());
      return;
    }
    gen(c->e.get());
    convert(c->e->ty, c->ty);
  }

  void genUnary(Expr::Unary* u, bool discard) {
    switch (u->op) {
      case AMPERSAND: {
        std::string t;
        if (addrConst(u, t)) I("LD", "HL", t); else genAddr(u->e.get());
        return;
      }
      case STAR: genLoad(u); return;
      case OP_INC: case OP_DEC: genIncDec(u->e.get(), u->op == OP_INC, true, discard, u->ty); return;
      case OP_NOT: genBool(u); return;
      case OP_PLUS: gen(u->e.get()); return;
      case OP_MINUS:
        gen(u->e.get());
        if (u->ty->isFloat()) lib(u->ty->kind == Type::F24 ? "F24_NEG" : "F16_NEG");
        else if (W(u->ty) == 1) I("NEG");
        else { I("XOR", "A"); I("SUB", "L"); I("LD", "L", "A"); I("SBC", "A", "A"); I("SUB", "H"); I("LD", "H", "A"); }
        return;
      case BIT_NOT:
        gen(u->e.get());
        if (W(u->ty) == 1) I("CPL");
        else { I("LD", "A", "L"); I("CPL"); I("LD", "L", "A"); I("LD", "A", "H"); I("CPL"); I("LD", "H", "A"); }
        return;
      default: internal("unary operator");
    }
  }

  void genBool(Expression* e) {                // 0 / 1 in reg A
    std::string lt = newL(), lend = newL();
    branch(e, lt, true);
    I("XOR", "A");
    J("", lend);
    L(lt);
    I("LD", "A", "1");
    L(lend);
  }

  // ---------------------------------------------------------------- binary
  static bool isCmp(TokenT op) {
    return op == OP_EQUAL || op == OP_NOT_EQUAL || op == OP_LESS || op == OP_LESS_OR_EQUAL || op == OP_MORE || op == OP_MORE_OR_EQUAL;
  }

  void genBinary(Expr::Binary* b) {
    TokenT op = b->op;
    if (isCmp(op) || op == OP_AND || op == OP_OR) { genBool(b); return; }
    if (b->opTy->isFloat()) { genFloatBinary(b); return; }
    switch (op) {
      case STAR: genMul(b); return;
      case OP_DIV: case OP_MOD: genDivMod(b); return;
      case BIT_LEFT_SHIFT: case BIT_RIGHT_SHIFT: genShift(b); return;
      default: break;
    }
    genAddSub(b);
  }

  // ---- floats: float_16t is a word (HL, second operand DE), float_24t is A:HL (second operand C:DE)
  bool simpleF24(Expression* e) {
    if (e->fconst) return true;
    e = strip(e);
    Place p;
    return e->ty->kind == Type::F24 && staticPlace(e, p);
  }

  void loadF24Second(Expression* e) {                    // C:DE <- e, A and HL stay
    if (e->fconst) { uint32_t b = Float::toF24(e->fv); I("LD", "DE", n16((int)(b & 0xFFFF))); I("LD", "C", n8((int)(b >> 16))); return; }
    Place p;
    staticPlace(strip(e), p);
    if (idxd(p)) { I("LD", "E", slot(p)); I("LD", "D", slot(p, 1)); I("LD", "C", slot(p, 2)); }
    else { I("LD", "DE", "(" + absText(p) + ")"); I("LD", "B", "A"); I("LD", "A", "(" + absText(p, 2) + ")"); I("LD", "C", "A"); I("LD", "A", "B"); }
  }

  // first operand -> A:HL (HL), second -> C:DE (DE)
  void floatPair(Expression* l, Expression* r, bool f24) {
    gen(l);
    if (!f24) { second16(r); return; }
    if (simpleF24(r)) { loadF24Second(r); return; }
    I("PUSH", "AF"); I("PUSH", "HL");
    gen(r);
    I("LD", "C", "A"); I("EX", "DE", "HL");
    I("POP", "HL"); I("POP", "AF");
  }

  void genFloatBinary(Expr::Binary* b) {
    bool f24 = b->opTy->kind == Type::F24;
    const char* fn = b->op == OP_PLUS ? "ADD" : b->op == OP_MINUS ? "SUB" : b->op == STAR ? "MUL" : "DIV";
    floatPair(b->l.get(), b->r.get(), f24);
    lib((std::string(f24 ? "F24_" : "F16_") + fn).c_str());
  }

  // ---- per function optimisation level (`#pragma optimize`), the command line level where none is set
  int levelOf(const FuncInfo* f) const { return f && f->decl && f->decl->optLevel >= 0 ? f->decl->optLevel : opt.optLevel; }
  int stmtLvl = -1;                  // `#pragma optimize` of the statement being generated, -1 = the function's
  int maxStmtLvl = -1;
  int fnLvl() const { return levelOf(fn); }
  int lvl() const { return stmtLvl >= 0 ? stmtLvl : levelOf(fn); }
  struct LvlScope {
    Codegen& g; int saved;
    LvlScope(Codegen& gg, int l) : g(gg), saved(gg.stmtLvl) { if (l >= 0) { g.stmtLvl = l; g.maxStmtLvl = std::max(g.maxStmtLvl, l); } }
    ~LvlScope() { g.stmtLvl = saved; }
  };
  // call of a runtime routine; the small level (-O1) links the compact loop version (@ZZC_ names), same register contract
  void rtCall(const char* name) {
    std::string n = lvl() == 1 ? "@ZZC_" + std::string(name + 4) : std::string(name);
    rt.insert(n);
    I("CALL", n);
  }

  // ---- -O1: park the first operand in a register the second one leaves alone instead of on the stack.
  // Call it with the first operand already evaluated; it evaluates `r` and returns true when the first
  // operand now waits in B (8 bit) / DE (16 bit) and false when it was pushed (pop it yourself).
  bool insertAt(size_t at, const char* op, const char* a = "", const char* b = "") {
    Ins i; i.op = op; i.a = a; i.b = b;
    code.insert(code.begin() + at, i);
    return true;
  }
  bool evalKeepA(Expression* r) {                // A = first operand
    size_t mark = code.size();
    gen(r);
    if (lvl() >= 1 && !interruptRegs(mark).count("BC")) return insertAt(mark, "LD", "B", "A");
    insertAt(mark, "PUSH", "AF");
    return false;
  }
  bool evalKeepHL(Expression* r) {               // HL = first operand
    size_t mark = code.size();
    gen(r);
    if (lvl() >= 1 && !interruptRegs(mark).count("DE")) return insertAt(mark, "EX", "DE", "HL");
    insertAt(mark, "PUSH", "HL");
    return false;
  }
  // after evalKeepA: r is in A. Result: E = r, A = first operand
  void restoreA(bool inB) { I("LD", "E", "A"); if (inB) I("LD", "A", "B"); else I("POP", "AF"); }
  // after evalKeepHL: r is in HL. Result: DE = r, HL = first operand
  void restoreHL(bool inDE) { I("EX", "DE", "HL"); if (!inDE) I("POP", "HL"); }

  void op8(TokenT op, const std::string& x) {
    switch (op) {
      case OP_PLUS: I("ADD", "A", x); break;
      case OP_MINUS: I("SUB", x); break;
      case AMPERSAND: I("AND", x); break;
      case BIT_OR: I("OR", x); break;
      case BIT_XOR: I("XOR", x); break;
      default: internal("op8");
    }
  }

  void byteOp(TokenT op, const std::string& reg, int v) {
    v &= 0xFF;
    if (op == AMPERSAND) {
      if (v == 0xFF) return;
      if (v == 0) { I("LD", reg, "0"); return; }
    } else if (op == BIT_OR) {
      if (v == 0) return;
      if (v == 0xFF) { I("LD", reg, "0xFF"); return; }
    } else if (v == 0) return;
    I("LD", "A", reg);
    op8(op, n8(v));
    I("LD", reg, "A");
  }

  void genAddSub(Expr::Binary* b) {
    TokenT op = b->op;
    Expression *l = b->l.get(), *r = b->r.get();
    int w = W(b->opTy);
    bool commut = op != OP_MINUS;

    if (w == 1) {
      if (r->isConst) {
        gen(l);
        int v = r->cv & 0xFF;
        if (op == OP_PLUS && v == 1) I("INC", "A");
        else if (op == OP_MINUS && v == 1) I("DEC", "A");
        else if ((op == OP_PLUS || op == OP_MINUS || op == BIT_OR || op == BIT_XOR) && v == 0) {}
        else if (op == AMPERSAND && v == 0xFF) {}
        else if (op == AMPERSAND && v == 0) I("XOR", "A");
        else op8(op, n8(v));
      } else if (simple8(r)) { gen(l); op8(op, operand8(r)); }
      else if (commut && simple8(l)) { gen(r); op8(op, operand8(l)); }
      else {
        gen(l);
        bool inB = evalKeepA(r);
        if (inB && commut) op8(op, "B");           // A = r, B = l
        else { restoreA(inB); op8(op, "E"); }
      }
      return;
    }

    // 16 bit
    if (r->isConst || (commut && l->isConst)) {
      Expression* k = r->isConst ? r : l;
      Expression* v = r->isConst ? l : r;
      gen(v);
      int32_t c = k->cv & 0xFFFF;
      if (op == OP_PLUS) addConst(c);
      else if (op == OP_MINUS) addConst(-c);
      else { byteOp(op, "H", c >> 8); byteOp(op, "L", c); }
      return;
    }
    if (simple16(r)) { gen(l); loadDE(r); }
    else if (commut && simple16(l)) { gen(r); loadDE(l); }
    else {
      gen(l);
      bool inDE = evalKeepHL(r);
      if (!(inDE && commut)) restoreHL(inDE);       // commutative and l waits in DE: HL = r, no swap needed
      op16(op);
      return;
    }
    op16(op);
  }

  void op16(TokenT op) {                       // HL = HL op DE
    switch (op) {
      case OP_PLUS: I("ADD", "HL", "DE"); break;
      case OP_MINUS: I("OR", "A"); I("SBC", "HL", "DE"); break;
      case AMPERSAND: case BIT_OR: case BIT_XOR: {
        I("LD", "A", "H"); op8(op, "D"); I("LD", "H", "A");
        I("LD", "A", "L"); op8(op, "E"); I("LD", "L", "A");
        break;
      }
      default: internal("op16");
    }
  }

  // second operand into E / DE, first operand is already in the accumulator
  void second(Expression* r, int w) {
    if (w == 1) {
      if (simple8(r)) { ldR8("E", r); return; }
      restoreA(evalKeepA(r));
    } else {
      if (simple16(r)) { loadDE(r); return; }
      restoreHL(evalKeepHL(r));
    }
  }

  static int log2exact(int32_t v) {
    if (v <= 0 || (v & (v - 1))) return -1;
    int k = 0;
    while ((1 << k) != v) k++;
    return k;
  }

  // u8 value zero extended to 16 bit ?
  Expression* zext8(Expression* e) {
    if (e->isConst) return (e->cv >= 0 && e->cv <= 255) ? e : nullptr;
    e = stripGroup(e);
    if (auto* c = as<Expr::Cast>(e)) {
      if (!c->e->ty->isArray() && c->e->ty->isInt() && W(c->e->ty) == 1 && !c->e->ty->isSigned() && W(c->ty) == 2) return c->e.get();
    }
    return nullptr;
  }


  // ---- multiplication by a constant: signed digit (NAF) Horner scheme, the accumulator is doubled
  //      and the multiplicand added / subtracted at every non zero digit. k = 1000 is
  //      (x << 10) - (x << 4) - (x << 3): 3 add/sub instead of the 6 a plain binary split needs.
  static std::vector<int> naf(uint32_t k, int bits) {
    std::vector<int> d;
    int64_t v = k;
    while (v != 0) {
      int digit = 0;
      if (v & 1) { digit = 2 - (int)(v & 3); v -= digit; }
      d.push_back(digit);
      v >>= 1;
    }
    d.resize(bits < (int)d.size() ? bits : d.size());      // digits above the width vanish modulo 2^bits
    return d;
  }

  // 16 bit accumulator << n: bytes are moved instead of shifted once the distance reaches 8
  void shiftLeftAcc(int w, int n) {
    if (w == 2 && n >= 8) { I("LD", "H", "L"); I("LD", "L", "0"); n -= 8; }
    for (; n > 0; n--) { if (w == 1) I("ADD", "A", "A"); else I("ADD", "HL", "HL"); }
  }

  // x * k with x in A / HL; false = a call to @ZZ_MUL8 / @ZZ_MUL16 is cheaper, nothing emitted
  bool mulByConst(int w, uint32_t k) {
    std::vector<int> d = naf(k, 8 * w);
    int top = -1;
    for (int i = 0; i < (int)d.size(); i++) if (d[i]) top = i;
    if (top < 0) { loadConst(0, w); return true; }
    int below = 0, shifts = 0, subs = 0;
    for (int i = 0; i < top; i++) if (d[i]) { below++; if (d[i] < 0) subs++; }
    bool negTop = d[top] < 0;
    // clock cycles of the inline sequence against the call (@ZZ_MUL8 about 205, @ZZ_MUL16 up to 550)
    int run = 0, cost = 0;
    shifts = 0;
    auto flush = [&]() { if (w == 2 && run >= 8) { cost += 11; run -= 8; } cost += run * (w == 1 ? 4 : 11); run = 0; };
    for (int i = top - 1; i >= 0; i--) { run++; shifts++; if (d[i]) { flush(); cost += w == 1 ? 4 : (d[i] < 0 ? 19 : 11); } }
    flush();
    cost += below ? (w == 1 ? 4 : 8) : 0;
    cost += negTop ? (w == 1 ? 8 : 24) : 0;
    if (Report::on() && fn) {
      Report::Event e; e.cat = "arith"; e.subject = "x * " + std::to_string(k) + " (" + std::to_string(8 * w) + " bit)";
      e.status = cost > (w == 1 ? 200 : 300) ? "REJECTED" : "APPLIED";
      e.reason = std::string("shift / add chain of ") + std::to_string(shifts) + " shifts and " + std::to_string(below + 1) + " terms is about " + std::to_string(cost) + " T by this decision's own table (not Opt::tstates); " +
                 (cost > (w == 1 ? 200 : 300) ? "the runtime routine (" + std::string(w == 1 ? "about 205" : "up to 550") + " T) is used" : "cheaper than the runtime routine (" + std::string(w == 1 ? "about 205" : "up to 550") + " T, threshold " + (w == 1 ? "200" : "300") + ")");
      Report::event(fn->label, e);
    }
    if (cost > (w == 1 ? 200 : 300)) return false;

    if (below) { if (w == 1) I("LD", "D", "A"); else { I("LD", "D", "H"); I("LD", "E", "L"); } }
    if (negTop) {
      if (w == 1) I("NEG");
      else { I("XOR", "A"); I("SUB", "L"); I("LD", "L", "A"); I("SBC", "A", "A"); I("SUB", "H"); I("LD", "H", "A"); }
    }
    int pending = 0;
    for (int i = top - 1; i >= 0; i--) {
      pending++;
      if (!d[i]) continue;
      shiftLeftAcc(w, pending); pending = 0;
      if (w == 1) { if (d[i] > 0) I("ADD", "A", "D"); else I("SUB", "D"); }
      else if (d[i] > 0) I("ADD", "HL", "DE");
      else { I("OR", "A"); I("SBC", "HL", "DE"); }
    }
    shiftLeftAcc(w, pending);
    return true;
  }

  void genMul(Expr::Binary* b) {
    Expression *l = b->l.get(), *r = b->r.get();
    int w = W(b->opTy);
    if (l->isConst && !r->isConst) std::swap(l, r);

    if (r->isConst) {
      int32_t k = r->cv & (w == 1 ? 0xFF : 0xFFFF);
      gen(l);
      if (k == 0) { loadConst(0, w); return; }
      if (k == 1) return;
      if (mulByConst(w, (uint32_t)k)) return;
      // generic
      if (w == 1) { I("LD", "E", n8(k)); rtCall("@ZZ_MUL8"); }
      else { I("LD", "DE", n16(k)); rtCall("@ZZ_MUL16"); }
      return;
    }

    if (w == 2) {
      // both operands are bytes: the product fits 16 bits
      Expression *zl = zext8(l), *zr = zext8(r);
      if (zl && zr) {
        if (opt.handMath) {                    // --hand-math: your @MUL16x8 (exact here, but about twice as slow)
          if (simple8(zr)) { gen(zl); I("LD", "L", "A"); I("LD", "H", "0"); loadA(zr); }
          else {
            gen(zr); I("PUSH", "AF");
            gen(zl); I("LD", "L", "A"); I("LD", "H", "0"); I("POP", "AF");
          }
          I("CALL", "@MUL16x8", "", "Use the hand written 16x8 multiplication");
          usesLib = true;
        } else {
          gen(zl);
          second(zr, 1);
          rtCall("@ZZ_MUL8W");
        }
        return;
      }
    }

    gen(l);
    second(r, w);
    if (w == 1) { rtCall("@ZZ_MUL8"); }
    else { rtCall("@ZZ_MUL16"); }
  }

  bool usesLib = false;

  void loadA(Expression* e) {                  // simple 8 bit expression -> reg A, nothing else touched
    VolScope vs(*this, isVolAccess(e));
    if (e->isConst) { loadConst(e->cv, 1); return; }
    Place p;
    if (!staticPlace(strip(e), p)) internal("loadA");
    loadPlace(p, 1);
  }


  // x / k or x % k for a byte x in A, k not a power of two, smax = most steps worth trying
  void genConstDivMod8(int k, int smax, bool isDiv) {
    if (isDiv) I("LD", "D", "0");
    for (int sh = smax; sh >= 0; sh--) {
      int m = k << sh;
      std::string nx = newL("dv");
      if (isDiv && sh != smax) I("SLA", "D");
      I("CP", n8(m));
      J("C", nx);
      I("SUB", n8(m));
      if (isDiv) I("INC", "D");
      L(nx);
    }
    if (isDiv) I("LD", "A", "D");
  }

  void genDivMod(Expr::Binary* b) {
    Expression *l = b->l.get(), *r = b->r.get();
    bool isDiv = b->op == OP_DIV;
    Type* t = b->opTy;
    int w = W(t);
    bool sgn = t->isSigned();

    if (r->isConst && !sgn && r->cv > 0) {
      int32_t k = r->cv;
      int sh = log2exact(k);
      if (sh >= 0) {                           // power of two
        gen(l);
        if (isDiv) shiftRight(w, sh, false);
        else if (w == 1) I("AND", n8(k - 1));
        else if (k <= 256) { I("LD", "H", "0"); I("LD", "A", "L"); I("AND", n8(k - 1)); I("LD", "L", "A"); }
        else { I("LD", "A", "H"); I("AND", n8((k - 1) >> 8)); I("LD", "H", "A"); }
        return;
      }
      if (w == 1 || k <= 255) {
        gen(l);
        if (opt.handMath) {   // --hand-math: @DIV8 and @DIV16x8 are exact for every 8 bit divisor (the 2026-12 Math.z80; older ones fail for divisors >= 128)
          usesLib = true;
          if (w == 1) {
            I("LD", "D", "A"); I("LD", "E", n8(k));
            I("CALL", "@DIV8", "", "Use the hand written 8 bit division");
            if (isDiv) I("LD", "A", "D");
          } else {
            I("LD", "A", n8(k));
            I("CALL", "@DIV16x8", "", "Use the hand written 16x8 division");
            if (!isDiv) { I("LD", "L", "A"); I("LD", "H", "0"); }
          }
          return;
        }
        if (w == 1) {
          // restoring division with the divisor shifted up: k<<s is subtracted when it fits (the
          // A_mod_10 trick of z80-heaven). 1 step per quotient bit, so it is short for big divisors
          int smax = 0;
          while ((k << (smax + 1)) <= 255) smax++;
          if (smax + 1 <= (isDiv ? 5 : 7)) { genConstDivMod8(k, smax, isDiv); return; }
          I("LD", "D", "A"); I("LD", "E", n8(k));
          rtCall("@ZZ_DIV8");
          if (isDiv) I("LD", "A", "D");
        } else {
          I("LD", "E", n8(k));
          rtCall("@ZZ_DIV16x8");
          if (!isDiv) { I("LD", "L", "A"); I("LD", "H", "0"); }
        }
        return;
      }
    }

    // unsigned 8 bit by a variable: the 8 bit routine (the generic path below works in 16 bit)
    if (!sgn && !r->isConst && w == 1) {
      gen(l);
      second(r, 1);
      I("LD", "D", "A");
      rtCall("@ZZ_DIV8");
      if (isDiv) I("LD", "A", "D");
      return;
    }
    // unsigned 16 bit by an 8 bit value: ZZ_DIV16x8 is exact for every divisor 1..255
    if (!sgn && w == 2 && !r->isConst) {
      if (Expression* zr = zext8(r)) {
        gen(l);
        if (simple8(zr)) { loadA(zr); }
        else { I("PUSH", "HL"); gen(zr); I("LD", "E", "A"); I("POP", "HL"); I("LD", "A", "E"); }
        if (opt.handMath) { usesLib = true; I("CALL", "@DIV16x8", "", "Use the hand written 16x8 division"); }
        else { I("LD", "E", "A"); rtCall("@ZZ_DIV16x8"); }
        if (!isDiv) { I("LD", "L", "A"); I("LD", "H", "0"); }
        return;
      }
    }

    // generic: always in 16 bit
    gen(l);
    if (w == 1) convert(t, sgn ? Types::I16() : Types::U16());
    if (r->isConst) {
      I("LD", "DE", n16(w == 1 && sgn ? (int)(int8_t)r->cv : r->cv));
    } else {
      I("PUSH", "HL");
      gen(r);
      if (w == 1) convert(t, sgn ? Types::I16() : Types::U16());
      I("EX", "DE", "HL");
      I("POP", "HL");
    }
    if (sgn) { rtCall("@ZZ_DIVS16"); }
    else { rtCall("@ZZ_DIVU16"); }
    if (!isDiv) I("EX", "DE", "HL");
    if (w == 1) I("LD", "A", "L");
  }

  void shiftRight(int w, int k, bool sgn) {
    if (k <= 0) return;
    if (w == 1) {
      if (k >= 8) { if (sgn) { I("ADD", "A", "A"); I("SBC", "A", "A"); } else I("XOR", "A"); return; }
      for (int i = 0; i < k; i++) I(sgn ? "SRA" : "SRL", "A");
      return;
    }
    if (k >= 16) {
      if (sgn) { I("LD", "A", "H"); I("ADD", "A", "A"); I("SBC", "A", "A"); I("LD", "H", "A"); I("LD", "L", "A"); }
      else I("LD", "HL", "0");
      return;
    }
    if (k >= 8) {
      I("LD", "L", "H");
      if (sgn) { I("LD", "A", "H"); I("ADD", "A", "A"); I("SBC", "A", "A"); I("LD", "H", "A"); }
      else I("LD", "H", "0");
      for (int i = 8; i < k; i++) I(sgn ? "SRA" : "SRL", "L");
      return;
    }
    for (int i = 0; i < k; i++) { I(sgn ? "SRA" : "SRL", "H"); I("RR", "L"); }
  }

  void shiftLeft(int w, int k) {
    if (k <= 0) return;
    if (w == 1) {
      if (k >= 8) { I("XOR", "A"); return; }
      for (int i = 0; i < k; i++) I("ADD", "A", "A");
      return;
    }
    if (k >= 16) { I("LD", "HL", "0"); return; }
    if (k >= 8) { I("LD", "H", "L"); I("LD", "L", "0"); k -= 8; }
    for (int i = 0; i < k; i++) I("ADD", "HL", "HL");
  }

  void genShift(Expr::Binary* b) {
    Expression *l = b->l.get(), *r = b->r.get();
    int w = W(b->opTy);
    bool left = b->op == BIT_LEFT_SHIFT;
    bool sgn = b->opTy->isSigned();
    gen(l);
    if (r->isConst) {
      if (left) shiftLeft(w, r->cv); else shiftRight(w, r->cv, sgn);
      return;
    }
    // variable count in reg B
    if (simple8(r) && w == 1) {
      ldR8("B", r);                                // may use HL, fine for 8 bit values
    } else if (r->ty && simple8(r) && w == 2) {
      Place p;
      if (staticPlace(strip(r), p) && p.k == Place::FRAME) I("LD", "B", idx(p.off));
      else { pushAcc(w); gen(r); I("LD", "B", "A"); popAcc(w); }
    } else { pushAcc(w); gen(r); I("LD", "B", "A"); popAcc(w); }
    std::string chk = newL("sh"), lp = newL("sh");
    I("INC", "B");
    J("", chk);
    L(lp);
    if (left) { if (w == 1) I("ADD", "A", "A"); else I("ADD", "HL", "HL"); }
    else if (w == 1) I(sgn ? "SRA" : "SRL", "A");
    else { I(sgn ? "SRA" : "SRL", "H"); I("RR", "L"); }
    L(chk);
    DJ(lp);
  }

  void pushAcc(int w) { if (w == 3) { I("PUSH", "AF"); I("PUSH", "HL"); } else I("PUSH", w == 1 ? "AF" : "HL"); }
  void popAcc(int w) { if (w == 3) { I("POP", "HL"); I("POP", "AF"); } else I("POP", w == 1 ? "AF" : "HL"); }

  // ---------------------------------------------------------------- conditions
  static std::string inv(const std::string& cc) {
    if (cc == "Z") return "NZ";
    if (cc == "NZ") return "Z";
    if (cc == "C") return "NC";
    if (cc == "NC") return "C";
    return cc;
  }

  // sets the flags for `first - second`
  void cmpFlags(Expression* first, Expression* second, Type* t, bool zeroTest) {
    if (t->isFloat()) {                          // the routines return the flags of `first - second` (NaN sorts below everything)
      bool f24 = t->kind == Type::F24;
      floatPair(first, second, f24);
      lib(f24 ? "F24_CMP" : "F16_CMP");
      return;
    }
    int w = W(t);
    bool sgn = t->isSigned();
    if (zeroTest && second->isConst && second->cv == 0) {
      gen(first);
      if (w == 1) I("OR", "A"); else { I("LD", "A", "H"); I("OR", "L"); }
      return;
    }
    if (w == 1) {
      gen(first);
      if (!sgn) {
        if (simple8(second)) I("CP", operand8(second));
        else { I("PUSH", "AF"); gen(second); I("LD", "E", "A"); I("POP", "AF"); I("CP", "E"); }
        return;
      }
      if (second->isConst) { I("XOR", "0x80"); I("CP", n8((second->cv & 0xFF) ^ 0x80)); return; }
      if (simple8(second)) ldR8("E", second);
      else { I("PUSH", "AF"); gen(second); I("LD", "E", "A"); I("POP", "AF"); }
      I("XOR", "0x80"); I("LD", "D", "A"); I("LD", "A", "E"); I("XOR", "0x80"); I("LD", "E", "A"); I("LD", "A", "D");
      I("CP", "E");
      return;
    }
    gen(first);
    if (sgn) { I("LD", "A", "H"); I("XOR", "0x80"); I("LD", "H", "A"); }
    if (second->isConst) {
      I("LD", "DE", n16(sgn ? (second->cv ^ 0x8000) : second->cv));
    } else {
      second16(second);
      if (sgn) { I("LD", "A", "D"); I("XOR", "0x80"); I("LD", "D", "A"); }
    }
    I("OR", "A");
    I("SBC", "HL", "DE");
  }

  void second16(Expression* r) {
    if (simple16(r)) { loadDE(r); return; }
    restoreHL(evalKeepHL(r));
  }

  // jump to `target` when the truth of `e` equals `jumpIfTrue`, fall through otherwise
  void branch(Expression* e, const std::string& target, bool jumpIfTrue) {
    if (e->isConst) { if ((e->cv != 0) == jumpIfTrue) J("", target); return; }
    if (e->fconst) { if ((e->fv != 0) == jumpIfTrue) J("", target); return; }
    e = stripGroup(e);
    if (auto* u = as<Expr::Unary>(e)) {
      if (u->op == OP_NOT) { branch(u->e.get(), target, !jumpIfTrue); return; }
    }
    if (auto* c = as<Expr::Cast>(e)) {
      if (c->e->ty->isScalar() && c->ty->isScalar() && c->ty->width() >= c->e->ty->width()) { branch(c->e.get(), target, jumpIfTrue); return; }
    }
    if (auto* b = as<Expr::Binary>(e)) {
      if (b->op == OP_AND) {
        if (!jumpIfTrue) { branch(b->l.get(), target, false); branch(b->r.get(), target, false); }
        else { std::string skip = newL(); branch(b->l.get(), skip, false); branch(b->r.get(), target, true); L(skip); }
        return;
      }
      if (b->op == OP_OR) {
        if (jumpIfTrue) { branch(b->l.get(), target, true); branch(b->r.get(), target, true); }
        else { std::string skip = newL(); branch(b->l.get(), skip, true); branch(b->r.get(), target, false); L(skip); }
        return;
      }
      if (isCmp(b->op)) {
        std::string cc;
        Expression *first = b->l.get(), *secondE = b->r.get();
        switch (b->op) {
          case OP_EQUAL: cc = "Z"; break;
          case OP_NOT_EQUAL: cc = "NZ"; break;
          case OP_LESS: cc = "C"; break;
          case OP_MORE_OR_EQUAL: cc = "NC"; break;
          case OP_MORE: cc = "C"; std::swap(first, secondE); break;
          case OP_LESS_OR_EQUAL: cc = "NC"; std::swap(first, secondE); break;
          default: break;
        }
        cmpFlags(first, secondE, b->opTy, b->op == OP_EQUAL || b->op == OP_NOT_EQUAL);
        J(jumpIfTrue ? cc : inv(cc), target);
        return;
      }
    }
    // plain value: test against zero
    int w = W(e->ty);
    gen(e);
    if (e->ty->kind == Type::F24) I("AND", "0x7F");                     // exponent 0 is zero, the sign does not count
    else if (e->ty->kind == Type::F16) { I("LD", "A", "H"); I("AND", "0x7C"); }
    else if (w == 1) I("OR", "A"); else { I("LD", "A", "H"); I("OR", "L"); }
    J(jumpIfTrue ? "NZ" : "Z", target);
  }

  // ---------------------------------------------------------------- assignment
  static bool pure(Expression* e) {
    if (!e) return true;
    if (as<Expr::Assign>(e) || as<Expr::Invoke>(e) || as<Expr::Suffix>(e)) return false;
    if (auto* u = as<Expr::Unary>(e)) { if (u->op == OP_INC || u->op == OP_DEC) return false; return pure(u->e.get()); }
    if (auto* g = as<Expr::Group>(e)) return pure(g->e.get());
    if (auto* c = as<Expr::Cast>(e)) return pure(c->e.get());
    if (auto* b = as<Expr::Binary>(e)) return pure(b->l.get()) && pure(b->r.get());
    if (auto* i = as<Expr::Index>(e)) return pure(i->base.get()) && pure(i->index.get());
    if (auto* f = as<Expr::Field>(e)) return pure(f->base.get());
    if (auto* t = as<Expr::Ternary>(e)) return pure(t->cond.get()) && pure(t->a.get()) && pure(t->b.get());
    return true;
  }

  void storeAcc(Expression* target, int w, bool discard) {       // acc -> target
    VolScope vs(*this, isVolAccess(target));
    Place p;
    if (staticPlace(target, p)) { storePlace(p, w); return; }
    pushAcc(w);
    genAddr(target);
    if (w == 3) {
      I("POP", "DE"); I("POP", "AF");
      I("LD", "(HL)", "E"); I("INC", "HL"); I("LD", "(HL)", "D"); I("INC", "HL"); I("LD", "(HL)", "A");
      if (!discard) I("EX", "DE", "HL");
    }
    else if (w == 1) { I("POP", "AF"); I("LD", "(HL)", "A"); }
    else {
      I("POP", "DE"); I("LD", "(HL)", "E"); I("INC", "HL"); I("LD", "(HL)", "D");
      if (!discard) I("EX", "DE", "HL");
    }
  }

  void genAssign(Expr::Assign* a, bool discard) {
    Expression* target = a->target.get();
    Type* tt = target->ty;

    if (tt->isStruct()) {
      uint32_t n = tt->size();
      genAddr(a->value.get());
      I("PUSH", "HL");
      genAddr(target);
      I("EX", "DE", "HL");
      I("POP", "HL");
      I("LD", "BC", n16((int)n));
      I("LDIR", "", "", "Copy the struct");
      return;
    }

    int w = W(tt);
    if (a->op != ASSIGN) { genCompound(a, discard); return; }

    Expression* val = a->value.get();
    Place p;
    if (staticPlace(target, p)) {
      if (val->isConst) {
        int32_t v = val->cv;
        if (p.k == Place::REGV) {
          I("LD", p.base, w == 1 ? n8(v) : n16(v));
          if (!discard) loadConst(v, w);
          return;
        }
        if (idxd(p)) {
          if (w == 1) I("LD", slot(p), n8(v));
          else { I("LD", slot(p), n8(v)); I("LD", slot(p, 1), n8(v >> 8)); }
          if (!discard) loadConst(v, w);
          return;
        }
        loadConst(v, w);
        storePlace(p, w);
        return;
      }
      gen(val);
      storePlace(p, w);
      return;
    }

    // target needs an address computation
    if (val->isConst || simple(val, w)) {
      genAddr(target);
      if (w == 1) {
        if (val->isConst) { I("LD", "(HL)", n8(val->cv)); if (!discard) loadConst(val->cv, 1); }
        else { loadA(val); I("LD", "(HL)", "A"); }
      } else {
        loadDE(val);
        I("LD", "(HL)", "E"); I("INC", "HL"); I("LD", "(HL)", "D");
        if (!discard) I("EX", "DE", "HL");
      }
      return;
    }
    gen(val);
    storeAcc(target, w, discard);
  }

  void genCompound(Expr::Assign* a, bool discard) {
    if (!pure(a->target.get())) throw std::runtime_error(Diag::where(a->tok->line, a->tok->col) + ": error: compound assignment with side effects in the left side, split it into two statements");
    Type* tt = a->target->ty;
    Type* ot = a->opTy;
    TokenT op;
    switch (a->op) {
      case ASSIGN_PLUS: op = OP_PLUS; break;
      case ASSIGN_MINUS: op = OP_MINUS; break;
      case ASSIGN_MUL: op = STAR; break;
      case ASSIGN_DIV: op = OP_DIV; break;
      case ASSIGN_MOD: op = OP_MOD; break;
      case ASSIGN_BIT_OR: op = BIT_OR; break;
      case ASSIGN_BIT_AND: op = AMPERSAND; break;
      case ASSIGN_BIT_XOR: op = BIT_XOR; break;
      case ASSIGN_SHL: op = BIT_LEFT_SHIFT; break;
      default: op = BIT_RIGHT_SHIFT; break;
    }
    expr_t lhs = a->target;
    if (!Types::same(tt, ot)) {
      auto c = std::make_shared<Expr::Cast>(ot, lhs);
      c->ty = ot; c->tok = a->tok;
      lhs = c;
    }
    Expr::Binary bin(op, lhs, a->value);
    bin.ty = bin.opTy = ot;
    bin.tok = a->tok;
    genBinary(&bin);
    convert(ot, tt);
    storeAcc(a->target.get(), W(tt), discard);
  }

  void genIncDec(Expression* target, bool inc, bool prefix, bool discard, Type* ty) {
    VolScope vs(*this, isVolAccess(target));
    int w = W(ty);
    int step = 1;
    if (ty->isPtr()) step = (int)ty->base->size();
    Place p;
    if (staticPlace(target, p)) {
      if (p.k == Place::REGV && !(isShadow(p.base) && w == 2 && step != 1)) {          // INC IY / INC IYL: one instruction (a shadow pair has no ADD)
        if (!discard && !prefix) loadPlace(p, w);
        if (w == 1 || step == 1) I(inc ? "INC" : "DEC", p.base);
        else { I("LD", "DE", n16(inc ? step : -step)); I("ADD", p.base, "DE"); }
        if (!discard && prefix) loadPlace(p, w);
        return;
      }
      if (w == 1) {
        if (idxd(p)) {
          if (!discard && !prefix) loadPlace(p, 1);
          I(inc ? "INC" : "DEC", slot(p));
          if (!discard && prefix) loadPlace(p, 1);
        } else {
          I("LD", "HL", absText(p));
          if (!discard && !prefix) I("LD", "A", "(HL)");
          I(inc ? "INC" : "DEC", "(HL)");
          if (!discard && prefix) I("LD", "A", "(HL)");
        }
        return;
      }
      loadPlace(p, 2);
      incHL(inc, step);
      storePlace(p, 2);
      if (!discard && !prefix) incHL(!inc, step);
      return;
    }
    genAddr(target);
    if (w == 1) {
      if (!discard && !prefix) I("LD", "A", "(HL)");
      I(inc ? "INC" : "DEC", "(HL)");
      if (!discard && prefix) I("LD", "A", "(HL)");
      return;
    }
    I("PUSH", "HL");
    I("RST", "0x20", "", "Load the word at (HL) to reg HL");
    incHL(inc, step);
    I("POP", "DE");
    I("EX", "DE", "HL");
    I("LD", "(HL)", "E"); I("INC", "HL"); I("LD", "(HL)", "D");
    I("EX", "DE", "HL");
    if (!discard && !prefix) incHL(!inc, step);
  }

  void incHL(bool inc, int step) {
    if (step <= 3) { for (int i = 0; i < step; i++) I(inc ? "INC" : "DEC", "HL"); return; }
    I("LD", "DE", n16(inc ? step : -step));
    I("ADD", "HL", "DE");
  }

  // ---------------------------------------------------------------- calls
  static std::string slotReg(int slot, int w) {
    static const char* r8[] = {"A", "E", "C"};
    static const char* r16[] = {"HL", "DE", "BC"};
    return w == 1 ? r8[slot] : r16[slot];
  }

  // the register of a parameter; a float_24t is named by the 8 bit register of its pair that decides the slot: A (A:HL) or C (C:DE)
  static std::string argReg(int slot, const Type* t) {
    if (t->kind == Type::F24) return slot == 0 ? "A" : "C";
    return slotReg(slot, W(t));
  }

  void popArg(int w, const std::string& reg) {
    if (w == 3) {
      if (reg == "A") { I("POP", "HL"); I("POP", "AF"); }
      else { I("POP", "DE"); I("POP", "AF"); I("LD", "C", "A"); }
    }
    else if (w == 2) I("POP", reg);
    else { I("POP", "AF"); if (reg != "A") I("LD", reg, "A"); }
  }

  bool argSimple(Expression* e, const std::string& reg) {
    if (e->isConst) return true;
    if (reg.size() == 2) return simple16(e);
    Expression* s = strip(e);
    Place p;
    if (W(s->ty) != 1 || !staticPlace(s, p)) return false;
    if (p.k == Place::REGV) return isShadow(p.base) ? reg == "A" : (reg == "A" || reg == "B" || reg == "C" || reg == "D" || reg == "E");     // LD H,IYL does not exist, LD B,C' neither
    return idxd(p) || reg == "A";
  }

  void loadReg(Expression* e, const std::string& reg) {
    if (reg.size() == 2) { loadPair(e, reg); return; }
    if (e->isConst) { if (reg == "A" && !(e->cv & 0xFF)) I("XOR", "A"); else I("LD", reg, n8(e->cv)); return; }
    Place p;
    staticPlace(strip(e), p);
    if (p.k == Place::REGV) I("LD", reg, p.base);
    else if (idxd(p)) I("LD", reg, slot(p));
    else I("LD", "A", "(" + absText(p) + ")");
  }

  void moveAccTo(int w, const std::string& reg) {
    if (w == 3) { if (reg == "C") { I("LD", "C", "A"); I("EX", "DE", "HL"); } return; }
    if (w == 1) { if (reg != "A") I("LD", reg, "A"); return; }
    if (reg == "HL") return;
    if (reg == "DE") I("EX", "DE", "HL");
    else { I("LD", "B", "H"); I("LD", "C", "L"); }
  }

  // call through a function pointer: the target travels in IY (nothing else uses it), `CALL @ZZ_ICALL`
  // is `JP (IY)` behind a CALL. Arguments use the normal slots, so up to 3 parameters work.
  void genIndirectCall(Expr::Invoke* c) {
    Type* ft = c->fnType;
    size_t n = c->args.size();
    std::vector<std::string> regs(n);
    for (size_t i = 0; i < n; i++) regs[i] = argReg((int)i, ft->params[i]);

    // a global pointer is read straight into IY at the end, anything else is parked on the stack
    std::string direct;
    Expression* callee = stripGroup(c->callee.get());
    bool parked = false;
    Place pl;
    if (auto* v = as<Expr::Var>(callee); v && !addrConst(callee, direct) && staticPlace(callee, pl, false) && pl.k == Place::ABS) direct = "(" + absText(pl) + ")";
    else if (addrConst(callee, direct)) direct = direct;       // a known function: IY gets its label
    else { gen(callee); I("PUSH", "HL"); parked = true; direct.clear(); }

    std::vector<size_t> complexArgs;
    for (size_t i = 0; i < n; i++) if (!argSimple(c->args[i].get(), regs[i])) complexArgs.push_back(i);
    std::stable_sort(complexArgs.begin(), complexArgs.end(), [&](size_t x, size_t y) { return (regs[x] == "A") > (regs[y] == "A"); });
    if (complexArgs.size() == 1) {
      size_t i = complexArgs[0];
      gen(c->args[i].get());
      moveAccTo(W(ft->params[i]), regs[i]);
    } else {
      for (size_t i : complexArgs) { gen(c->args[i].get()); pushAcc(W(ft->params[i])); }
      for (size_t k = complexArgs.size(); k-- > 0;) {
        size_t i = complexArgs[k];
        popArg(W(ft->params[i]), regs[i]);
      }
    }
    for (size_t i = 0; i < n; i++)
      if (std::find(complexArgs.begin(), complexArgs.end(), i) == complexArgs.end()) loadReg(c->args[i].get(), regs[i]);

    if (regIY) {
      // IY belongs to a variable, so the target travels in IX (the callee keeps IX like everything that is called): park the
      // caller's IX under it, call, bring it back. `EX (SP),IX` swaps the parked target with the saved IX in one go
      if (parked) I("EX", "(SP)", "IX"); else { I("PUSH", "IX"); I("LD", "IX", direct); }     // (flushCode writes the opcode as bytes, the assembler has no EX (SP),IX)
      rt.insert("@ZZ_ICALLX");
      I("CALL", "@ZZ_ICALLX");
      I("POP", "IX");
      return;
    }
    if (parked) I("POP", "IY"); else I("LD", "IY", direct);
    rt.insert("@ZZ_ICALL");
    I("CALL", "@ZZ_ICALL");
  }

  // registers the callee reads (the argument registers), for the liveness of -O1: only when they are all known
  void noteUses(FuncInfo* f, const std::vector<std::string>& regs) {
    const auto& bd = f->decl->bind;
    if (bd.bound && regs.empty()) return;                           // a routine that takes nothing may still read what it likes
    uint32_t m = 0;
    for (size_t i = 0; i < regs.size(); i++) {
      if (W(f->type->params[i]) == 3) { m |= i == 0 ? (Opt::rA | Opt::rH | Opt::rL) : (Opt::rC | Opt::rD | Opt::rE); continue; }
      for (char ch : regs[i]) {
        int ri = Opt::regIndex(std::string(1, ch));
        if (ri < 0) return;
        m |= Opt::bitOf(ri);
      }
    }
    code.back().uses = m; code.back().usesKnown = true;
  }

  void genCall(Expr::Invoke* c) {
    if (!c->fn) { genIndirectCall(c); return; }
    FuncInfo* f = c->fn;
    Decl::Func* d = f->decl;
    const auto& bd = d->bind;
    const std::string& label = f->label;
    size_t n = c->args.size();

    // intrinsics
    if (label == "$in") {
      Expression* port = c->args[0].get();
      if (port->isConst) I("IN", "A", "(" + n8(port->cv) + ")");
      else { gen(port); I("LD", "C", "A"); I("IN", "A", "(C)"); }
      return;
    }
    if (label == "$out") {
      Expression *port = c->args[0].get(), *val = c->args[1].get();
      if (port->isConst) { gen(val); I("OUT", "(" + n8(port->cv) + ")", "A"); return; }
      gen(port); I("LD", "C", "A");
      if (simple8(val)) loadA(val);
      else { I("PUSH", "BC"); gen(val); I("POP", "BC"); }
      I("OUT", "(C)", "A");
      return;
    }

    std::vector<std::string> regs(n);
    for (size_t i = 0; i < n; i++) {
      if (bd.bound && !bd.in.empty()) regs[i] = bd.in[i];
      else regs[i] = argReg((int)i, f->type->params[i]);
    }

    std::vector<size_t> complexArgs;
    for (size_t i = 0; i < n; i++) if (!argSimple(c->args[i].get(), regs[i])) complexArgs.push_back(i);
    std::stable_sort(complexArgs.begin(), complexArgs.end(), [&](size_t x, size_t y) { return (regs[x] == "A") > (regs[y] == "A"); });

    if (complexArgs.size() == 1) {
      size_t i = complexArgs[0];
      gen(c->args[i].get());
      moveAccTo(W(f->type->params[i]), regs[i]);
    } else {
      for (size_t i : complexArgs) { gen(c->args[i].get()); pushAcc(W(f->type->params[i])); }
      for (size_t k = complexArgs.size(); k-- > 0;) {
        size_t i = complexArgs[k];
        popArg(W(f->type->params[i]), regs[i]);
      }
    }
    for (size_t i = 0; i < n; i++)
      if (std::find(complexArgs.begin(), complexArgs.end(), i) == complexArgs.end()) loadReg(c->args[i].get(), regs[i]);

    // a hand written routine that says it destroys IY / IYH / IYL while a variable lives there: keep the variable on the stack
    bool saveIY = false;
    if (regIY && bd.bound && bd.hasClobber)
      for (auto& r : bd.clobber) if (r == "IY" || r == "IYH" || r == "IYL") saveIY = true;
    if (saveIY) I("PUSH", "IY", "", "A variable lives in IY, the routine destroys it");
    if (label == "$ldir") I("LDIR");
    else if (label.compare(0, 4, "RST ") == 0) { I("RST", label.substr(4)); noteUses(f, regs); }
    else {
      if (label == "@ZZ_MEMSET") rt.insert(label);
      I("CALL", label);
      noteUses(f, regs);
    }
    if (saveIY) I("POP", "IY");

    if (bd.bound && !bd.out.empty() && !f->ret->isVoid()) {
      int w = W(f->ret);
      if (w == 1) { if (bd.out != "A") I("LD", "A", bd.out); }
      else if (bd.out == "DE") I("EX", "DE", "HL");
      else if (bd.out == "BC") { I("LD", "H", "B"); I("LD", "L", "C"); }
    }
  }

  // ======================================================================== statements
  void genStmt(Statement* s) {
    if (!s) return;
    LvlScope levelScope(*this, s->optLevel);
    if (auto* b = as<Stmt::Block>(s)) { for (auto& x : b->body) genStmt(x.get()); return; }
    if (auto* e = as<Stmt::ExprStmt>(s)) { gen(e->e.get(), true); return; }
    if (auto* v = as<Decl::Var>(s)) { for (auto& x : v->initCode) genStmt(x.get()); return; }
    if (auto* i = as<Stmt::If>(s)) {
      std::string le = newL();
      branch(i->cond.get(), le, false);
      genStmt(i->then.get());
      if (i->els) {
        std::string lend = newL();
        J("", lend);
        L(le);
        genStmt(i->els.get());
        L(lend);
      } else L(le);
      return;
    }
    if (auto* w = as<Stmt::While>(s)) {
      std::string top = newL(), end = newL();
      L(top);
      branch(w->cond.get(), end, false);
      breakL.push_back(end); contL.push_back(top);
      genStmt(w->body.get());
      breakL.pop_back(); contL.pop_back();
      J("", top);
      L(end);
      return;
    }
    if (auto* d = as<Stmt::Do>(s)) {
      std::string top = newL(), cont = newL(), end = newL();
      L(top);
      breakL.push_back(end); contL.push_back(cont);
      genStmt(d->body.get());
      breakL.pop_back(); contL.pop_back();
      L(cont);
      branch(d->cond.get(), top, true);
      L(end);
      return;
    }
    if (auto* f = as<Stmt::For>(s)) {
      std::string top = newL(), cont = newL(), end = newL();
      if (f->init) genStmt(f->init.get());
      L(top);
      if (f->cond) branch(f->cond.get(), end, false);
      breakL.push_back(end); contL.push_back(cont);
      genStmt(f->body.get());
      breakL.pop_back(); contL.pop_back();
      L(cont);
      if (f->step) gen(f->step.get(), true);
      J("", top);
      L(end);
      return;
    }
    if (auto* r = as<Stmt::Return>(s)) {
      if (r->value) gen(r->value.get());
      if ((fn->frame == 0 && !fn->isInterrupt) || fn->isNaked) I("RET"); else J("", retLabel);
      return;
    }
    if (as<Stmt::Break>(s)) { J("", breakL.back()); return; }
    if (as<Stmt::Continue>(s)) { J("", contL.back()); return; }
    if (auto* g = as<Stmt::Goto>(s)) { J("", "@" + fnBase + "__" + g->name); return; }
    if (auto* l = as<Stmt::Label>(s)) { L("@" + fnBase + "__" + l->name); return; }
    if (auto* sw = as<Stmt::Switch>(s)) { genSwitch(sw); return; }
    if (auto* c = as<Stmt::Case>(s)) { L(caseLabel.at(c)); return; }
    if (auto* a = as<Stmt::Asm>(s)) { genAsm(a); return; }
    if (as<Decl::Struct>(s) || as<Decl::Enum>(s) || as<Decl::Typedef>(s)) return;
    internal("unhandled statement");
  }

  // A switch on a byte (or a 16 bit int / enum) whose case values lie close together: one indexed jump instead of a chain of compares.
  //     SUB min ; CP range ; JP NC,default ; ADD A,A ; LD E,A ; LD D,0 ; LD HL,table ; ADD HL,DE ; LD E,(HL) ; INC HL ; LD D,(HL) ; EX DE,HL ; JP (HL)
  // about 88 T-states and 20 + 2 * range bytes, whichever case it is; the chain costs about 16 per compare (23 for 16 bits). Holes in the range jump to `default`.
  // A 16 bit value is first made an index in A: HL - min must have a zero high byte (`LD A,H ; OR A ; JP NZ,default`, or a 16 bit SUB / SBC), which is right for signed and unsigned alike.
  std::string swNote;                                              // --opt-report: why the last switch strategy was (not) taken
  bool switchTable(const std::vector<Stmt::Case*>& cs, int w, bool sg, const std::string& deflt) {
    const int lv = lvl();
    const int N = (int)cs.size();
    if (lv < 1 || N < 4) { swNote = lv < 1 ? "jump tables need -O1" : "jump table needs at least 4 cases"; return false; }
    const int mask = w == 1 ? 0xFF : 0xFFFF;
    std::vector<std::pair<int, Stmt::Case*>> k;                    // value in the order the type compares them (signed: as a negative number)
    for (auto* c : cs) { int v = c->cv & mask; k.push_back({sg ? (w == 1 ? (int)(int8_t)v : (int)(int16_t)v) : v, c}); }
    std::sort(k.begin(), k.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const int lo = k.front().first, R = k.back().first - lo + 1;
    if (R > 128) { swNote = "the values span " + std::to_string(R) + " (> 128): a table would be mostly empty"; return false; }
    const bool wide = w == 2;
    const int tableBytes = 20 + 2 * R + (wide ? ((lo & 0xFFFF) ? 11 : 6) : ((lo & 0xFF) ? 0 : -2));
    bool use;
    if (lv >= 3) use = N >= (wide ? 8 : 9) && R <= 3 * N;         // speed: the chain averages 8 * N + 16 T-states (12 * N + 24 for 16 bits), the table 88 (about 120)
    else if (lv == 2) use = N >= (wide ? 10 : 12) && R <= 2 * N;
    else use = tableBytes < (wide ? 10 : 4) * N;                  // -O1: only when it is smaller than the chain
    if (Report::on()) {
      const std::string sh = std::to_string(N) + " cases over a range of " + std::to_string(R);
      swNote = (use ? "jump table (" + std::to_string(tableBytes) + " B of code and table): " : "no jump table: ") + sh +
               (lv >= 3 ? std::string(use ? "" : " (at -O3 a table needs ") + (use ? "" : std::to_string(wide ? 8 : 9) + "+ cases and a range of at most 3 x cases)") :
                lv == 2 ? std::string(use ? "" : " (at -O2 a table needs ") + (use ? "" : std::to_string(wide ? 10 : 12) + "+ cases and a range of at most 2 x cases)") :
                          std::string(use ? "" : " (at -O1 a table is used only when it is smaller than the compare chain)"));
    }
    if (!use) return false;
    const std::string tbl = newL("tab");
    if (wide) {
      if (lo & 0xFFFF) { I("LD", "A", "L"); I("SUB", n8(lo)); I("LD", "L", "A"); I("LD", "A", "H"); I("SBC", "A", n8(lo >> 8)); J("NZ", deflt); I("LD", "A", "L"); }
      else { I("LD", "A", "H"); I("OR", "A"); J("NZ", deflt); I("LD", "A", "L"); }
    } else if (lo & 0xFF) I("SUB", n8(lo));
    I("CP", std::to_string(R));
    J("NC", deflt);
    I("ADD", "A", "A");
    I("LD", "E", "A");
    I("LD", "D", "0");
    I("LD", "HL", tbl);
    I("ADD", "HL", "DE");
    I("LD", "E", "(HL)");
    I("INC", "HL");
    I("LD", "D", "(HL)");
    I("EX", "DE", "HL");
    I("JP", "(HL)");
    L(tbl);
    std::string row;
    for (int i = 0; i < R; i++) {
      std::string t = deflt;
      for (auto& p : k) if (p.first == lo + i) t = caseLabel.at(p.second);
      row += (row.empty() ? "" : ", ") + t;
      if ((i & 7) == 7 || i + 1 == R) { I("DW", row); row.clear(); }
    }
    return true;
  }

  // Sparse cases of a byte: compare with the middle one, go to its half (`CP k ; JP Z,case ; JP C,lower`), three or fewer are compared one by one.
  // A signed byte gets 0x80 added first, which puts -128..127 in the order of 0..255.
  void searchRange(const std::vector<std::pair<int, Stmt::Case*>>& k, int l, int r, const std::string& deflt) {
    const int n = r - l;
    if (n <= 3) {
      for (int i = l; i < r; i++) { I("CP", n8(k[i].first)); J("Z", caseLabel.at(k[i].second)); }
      J("", deflt);
      return;
    }
    const int m = l + n / 2;
    const std::string low = newL();
    I("CP", n8(k[m].first));
    J("Z", caseLabel.at(k[m].second));
    J("C", low);
    searchRange(k, m + 1, r, deflt);
    L(low);
    searchRange(k, l, m, deflt);
  }

  bool switchSearch(const std::vector<Stmt::Case*>& cs, bool sg, const std::string& deflt) {
    const int lv = lvl(), N = (int)cs.size();
    if (lv < 2 || N < (lv >= 3 ? 8 : 12)) { if (Report::on()) swNote += std::string("; no binary search: ") + (lv < 2 ? "needs -O2" : std::to_string(N) + " cases, it needs " + (lv >= 3 ? "8" : "12")); return false; }
    std::vector<std::pair<int, Stmt::Case*>> k;
    for (auto* c : cs) k.push_back({(c->cv + (sg ? 0x80 : 0)) & 0xFF, c});
    std::sort(k.begin(), k.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (sg) I("ADD", "A", "0x80");
    searchRange(k, 0, (int)k.size(), deflt);
    return true;
  }

  void genSwitch(Stmt::Switch* sw) {
    Type* t = sw->cond->ty;
    int w = W(t);
    std::string end = newL();
    std::string deflt = end;
    gen(sw->cond.get());
    std::vector<Stmt::Case*> plain;
    for (auto* c : sw->cases) {
      std::string lbl = newL("case");
      caseLabel[c] = lbl;
      if (c->isDefault) deflt = lbl; else plain.push_back(c);
    }
    swNote.clear();
    const auto swRep = [&](const char* how) {
      if (!Report::on() || !fn) return;
      Report::Event e; e.cat = "switch"; e.status = "APPLIED"; e.subject = std::to_string(plain.size()) + " case" + (plain.size() == 1 ? "" : "s") + ": " + how;
      e.reason = swNote.empty() ? "threshold rule (no cost estimate is made for switch strategies)" : swNote + " (threshold rule, no cost estimate is made)";
      e.at = Diag::at(sw->tok ? sw->tok->line : 0);
      Report::event(fn->label, e);
    };
    if ((w == 1 || w == 2) && switchTable(plain, w, t->isSigned(), deflt)) swRep("jump table");
    else if (w == 1 && switchSearch(plain, t->isSigned(), deflt)) swRep("binary search");
    else {
      swRep("compare chain");
      for (auto* c : plain) {
        const std::string& lbl = caseLabel.at(c);
        if (w == 1) { I("CP", n8(c->cv)); J("Z", lbl); }
        else {
          std::string nx = newL();
          I("LD", "A", "L"); I("CP", n8(c->cv)); J("NZ", nx);
          I("LD", "A", "H"); I("CP", n8(c->cv >> 8)); J("Z", lbl);
          L(nx);
        }
      }
      J("", deflt);
    }
    breakL.push_back(end);
    genStmt(sw->body.get());
    breakL.pop_back();
    L(end);
  }

  void genAsm(Stmt::Asm* a) {
    std::string text = a->text;
    std::istringstream ss(text);
    std::string line;
    while (std::getline(ss, line)) {
      line = Trim(line);
      if (line.empty()) continue;
      std::string res;                                                  // {name} is replaced outside comments, strings and 'c'
      for (size_t i = 0; i < line.size();) {
        if (size_t j = Utils::AsmSkip(line, i); j > i) { res += line.substr(i, j - i); i = j; continue; }
        size_t e;
        if (line[i] == '{' && (e = line.find('}', i)) != std::string::npos) {
          const std::string n = Trim(line.substr(i + 1, e - i - 1));
          Symbol* s = nullptr;
          for (auto& r : a->refs) if (r.first == n) s = r.second;
          if (s) {
            std::string rep;
            if (s->kind == Symbol::GLOBAL && !s->reg.empty()) {            // `#pragma reg`: the register itself
              if (s->reg != "IY") throw std::runtime_error(Diag::where(a->tok->line, a->tok->col) + ": error: {" + n + "} lives in " + s->reg + ", which the assembler has no name for; write the opcode bytes (DB 0xFD, ...) or keep the variable in IY");
              rep = "IY";
            }
            else if (s->kind == Symbol::GLOBAL) rep = s->hasAddr ? hex16((int)s->addr) : s->label;
            else if (s->kind == Symbol::FUNC) rep = s->fn->label;
            else rep = "IX+" + std::to_string(s->off);
            res += rep; i = e + 1; continue;
          }
        }
        res += line[i++];
      }
      line = res;
      bool isLabel = line.back() == ':';
      RAW(isLabel ? line : "  " + line);
    }
  }

  // ======================================================================== functions
  std::string signature(Decl::Func* d) {
    std::string s = d->name + "(";
    for (size_t i = 0; i < d->params.size(); i++) s += (i ? ", " : "") + Types::str(d->params[i].type) + " " + d->params[i].name;
    return s + ") -> " + Types::str(d->ret);
  }

  // -O2: `CALL x` straight before `RET` becomes `JP x` (the callee returns to our caller, saves a stack slot and 17 T-states)
  void tailCalls() {
    for (size_t i = 0; i + 1 < code.size(); i++) {
      Ins& c = code[i];
      if ((c.lvl >= 0 ? c.lvl : fnLvl()) < 3) continue;
      if (c.kind != Ins::NORMAL || c.op != "CALL" || !c.b.empty() || code[i + 1].kind != Ins::NORMAL || code[i + 1].op != "RET" || !code[i + 1].a.empty()) continue;
      c.op = "JP";
      code.erase(code.begin() + i + 1);                          // the RET behind it can not be reached any more
    }
  }

  // ---------------------------------------------------------------- -O3: copies of a function for constant arguments
  // `emit(1, x)` where `emit(uint8_t mode, uint8_t v)` branches on `mode`: the call gets a copy of the function with `LD A,1` in front of its (not yet
  // optimised) code, the optimiser folds the constant through it. The generic function stays. A copy is made when the weighted T-states it saves
  // (loops count x8) outweigh its size, a call in a loop pays more attention than one outside.
  struct CloneSrc { std::vector<Ins> pre; int level = 0; Opt::M back = 0; bool framed = false; int T = 0, B = 0; };
  struct CloneRes { std::vector<Ins> code; std::string label, name; int T = 0, B = 0; uint32_t clob = 0; bool ok = false, emitted = false; FuncInfo* fn = nullptr; std::string why; };
  std::map<FuncInfo*, CloneSrc> cloneSrc;
 public:
  std::map<std::string, std::pair<int, int>> fnCost;      // function label -> weighted T-states, bytes of its final code
 private:
  std::map<std::string, CloneRes> cloneCache;
  std::map<FuncInfo*, int> cloneCount;
  std::vector<CloneRes*> cloneOrder;                      // the copies that are emitted, in the order they were made
  std::deque<FuncInfo> cloneInfos;                         // one per copy, for --map
  struct CloneOut { FuncInfo* fi; std::string text; uint32_t bytes; bool approx; };

  static int weightedT(const std::vector<Ins>& v, int* bytes) { return Opt::weighted(v, bytes); }
  static int siteWeight(const std::vector<Ins>& v, size_t i) {
    std::map<std::string, size_t> at;
    for (size_t k = 0; k < v.size(); k++) if (v[k].kind == Ins::LABEL) at[v[k].op] = k;
    std::set<size_t> heads;                                         // the loops that contain the site, a loop with two jumps back counts once
    for (size_t j = i; j < v.size(); j++) if (v[j].kind == Ins::BRANCH && !v[j].b.empty()) { auto it = at.find(v[j].b); if (it != at.end() && it->second < i) heads.insert(it->second); }
    const int depth = (int)heads.size();
    int w = 1; for (int d = 0; d < std::min(depth, 2); d++) w *= 8;
    return w;
  }
  static Opt::M regsMask(const std::string& r) {
    Opt::M m = 0;
    for (char ch : r) { int ri = Opt::regIndex(std::string(1, ch)); if (ri >= 0) m |= Opt::bitOf(ri); }
    return m;
  }
  // the immediate that the argument register holds when the CALL at v[i] is reached (straight line code in front of it)
  static bool argConst(const std::vector<Ins>& v, size_t i, const std::string& reg, int& val) {
    const Opt::M mask = regsMask(reg);
    for (size_t j = i; j-- > 0;) {
      const Ins& c = v[j];
      if (c.kind != Ins::NORMAL || c.op == "CALL" || c.op == "RST" || c.op == "RET" || c.op == "JP") return false;
      const Opt::Eff e = Opt::effects(c);
      if (e.unknown) return false;
      if (e.wr & mask) return c.op == "LD" && c.a == reg && !c.vol && Opt::parseNum(c.b, val);
    }
    return false;
  }
  Opt::M backMask(FuncInfo* f) {
    if (f->isNaked || f->isInterrupt || (f->decl && f->decl->bind.bound)) return Opt::REG8;
    if (f->ret && f->ret->isVoid()) return 0;
    if (f->ret && f->ret->isScalar() && f->ret->width() == 1) return Opt::rA;
    if (f->ret && f->ret->isScalar() && f->ret->width() == 2) return Opt::rH | Opt::rL;
    return Opt::rA | Opt::rH | Opt::rL;
  }

  void noteCloneSource(int runLevel) {
    if (runLevel < 3 || !fn || fn->isNaked || fn->isInterrupt || (fn->decl && fn->decl->bind.bound) || fn->name == "main" || fn->name == "setup" || fn->params.empty() || fn->params.size() > 3 || regShadow || regIY || fnShadow) return;
    for (auto* ps : fn->params) if (!ps->type || !ps->type->isScalar() || ps->type->isFloat() || W(ps->type) == 3) return;
    if (code.empty() || code[0].kind != Ins::LABEL || code[0].op != fn->label) return;
    for (auto& c : code) {
      if (c.kind == Ins::RAW) return;
      if (c.kind == Ins::NORMAL && c.op == "CALL" && (c.a == fn->label || c.b == fn->label)) return;           // recursive
    }
    CloneSrc cs;
    cs.pre = code; cs.level = runLevel; cs.back = backMask(fn); cs.framed = fn->frame > 0;
    cloneSrc[fn] = cs;
  }
  void recordCloneSource() {
    auto it = cloneSrc.find(fn);
    if (it == cloneSrc.end() || !it->second.pre.size()) return;
    it->second.T = weightedT(code, &it->second.B);
  }

  // build (or find) the copy of `F` for the constant arguments `consts` (register -> text of the value)
  CloneRes* makeClone(FuncInfo* F, const std::vector<std::pair<std::string, std::string>>& consts) {
    std::string key = F->label;
    for (auto& k : consts) key += "|" + k.first + "=" + k.second;
    auto it = cloneCache.find(key);
    if (it != cloneCache.end()) return &it->second;
    CloneRes& res = cloneCache[key];
    const CloneSrc& cs = cloneSrc[F];
    if (cloneCount[F] >= 4) { res.why = "'" + F->name + "' already has 4 copies"; return &res; }
    std::vector<Ins> cl = cs.pre;
    const std::string label = F->label + "_c" + std::to_string(cloneCount[F] + 1);
    if (funcByLabel.count(label)) { res.why = "the label " + label + " is already used"; return &res; }
    std::map<std::string, std::string> rn;
    for (auto& c : cl) if (c.kind == Ins::LABEL) {
      if (c.op == F->label) rn[c.op] = label;
      else if (c.op.compare(0, F->label.size() + 2, F->label + "__") == 0) rn[c.op] = label + c.op.substr(F->label.size());
      else { res.why = "'" + F->name + "' has a label of its own that cannot be renamed for a copy"; return &res; }
    }
    for (auto& c : cl) {
      if (c.kind == Ins::LABEL) c.op = rn[c.op];
      else if (c.kind == Ins::BRANCH) { auto r = rn.find(c.b); if (r != rn.end()) c.b = r->second; }
      else if (c.kind == Ins::NORMAL) { auto r = rn.find(c.a); if (r != rn.end()) c.a = r->second; r = rn.find(c.b); if (r != rn.end()) c.b = r->second; }
    }
    std::vector<Ins> loads;
    for (auto& k : consts) { Ins l; l.op = "LD"; l.a = k.first; l.b = k.second; l.lvl = cl[0].lvl; loads.push_back(l); }
    cl.insert(cl.begin() + 1, loads.begin(), loads.end());
    FuncInfo* sv = fn;
    fn = F;
    peephole(cl);
    Opt::run(cl, cs.level, fnLvl(), cs.back, cs.framed && !F->isNaked && !F->isInterrupt);
    peephole(cl);
    if (cs.level >= 3) { std::swap(code, cl); tailCalls(); std::swap(code, cl); }
    fn = sv;
    res.code = cl; res.label = label; res.name = F->name;
    res.T = weightedT(cl, &res.B);
    res.clob = Opt::written(cl);
    return &res;
  }

  void cloneCalls(int runLevel) {
    if (runLevel < 3 || regShadow || regIY || fnShadow || !fn || fn->isNaked || fn->isInterrupt) return;
    if (funcByLabel.empty()) for (auto* f : sema.funcs) if (!f->label.empty()) funcByLabel[f->label] = f;
    bool changed = false;
    for (size_t i = 0; i < code.size(); i++) {
      Ins& c = code[i];
      if (c.kind != Ins::NORMAL || c.op != "CALL" || !c.b.empty() || c.vol) continue;
      auto fi = funcByLabel.find(c.a);
      if (fi == funcByLabel.end() || fi->second == fn) continue;
      FuncInfo* F = fi->second;
      auto sit = cloneSrc.find(F);
      if (sit == cloneSrc.end() || !sit->second.T) continue;
      std::vector<std::pair<std::string, std::string>> consts;
      Opt::M cm = 0;
      for (size_t k = 0; k < F->type->params.size(); k++) {
        Type* pt = F->type->params[k];
        const int w = W(pt);
        const std::string reg = slotReg((int)k, w);
        int val;
        if (!argConst(code, i, reg, val)) continue;
        consts.push_back({reg, std::to_string(w == 1 ? (val & 0xFF) : (val & 0xFFFF))});
        cm |= regsMask(reg);
      }
      if (consts.empty()) continue;
      CloneRes* r = makeClone(F, consts);
      std::string what;
      if (Report::on()) { for (auto& k : consts) what += (what.empty() ? "" : ", ") + k.first + "=" + k.second; what = "call to " + F->name + " with " + what; }
      auto rep = [&](const char* status, const std::string& why, bool cost, long dT, long dB) {
        if (!Report::on()) return;
        Report::Event e; e.cat = "clone"; e.status = status; e.subject = what; e.reason = why; e.cost = cost; e.dT = (int)dT; e.dB = (int)dB;
        e.how = cost ? "generic function minus the copy, x the weight of the call site" : "";
        Report::event(fn->label, e);
      };
      if (r->label.empty()) { rep("SKIPPED", r->why.empty() ? "no copy can be made" : r->why, false, 0, 0); continue; }
      const CloneSrc& cs = sit->second;
      const int saved = cs.T - r->T;
      const int sw = siteWeight(code, i);
      if (!r->ok) {
        // worth it? the saving per call, weighted by the loops around this call and inside the function, against the bytes of the copy
        if (saved < 12) { rep("REJECTED", "the copy saves " + std::to_string(saved) + " T per call, less than the 12 T it needs to be worth a copy", true, -(long)saved * sw, 0); continue; }
        if (r->B > cs.B + 2) { rep("REJECTED", "the copy (" + std::to_string(r->B) + " B) is larger than the generic function (" + std::to_string(cs.B) + " B)", true, -(long)saved * sw, r->B); continue; }
        if ((long)saved * sw < 6L * r->B) { rep("REJECTED", "saving " + std::to_string(saved) + " T x call site weight " + std::to_string(sw) + " is less than 6 x the copy's " + std::to_string(r->B) + " B", true, -(long)saved * sw, r->B); continue; }
        r->ok = true; cloneCount[F]++;
        rep("APPLIED", "new copy " + r->label + ": saving " + std::to_string(saved) + " T per call x call site weight " + std::to_string(sw) + " pays for " + std::to_string(r->B) + " B", true, -(long)saved * sw, r->B);
      } else rep("APPLIED", "calls the existing copy " + r->label + " (" + std::to_string(saved) + " T less per call, call site weight " + std::to_string(sw) + ")", true, -(long)saved * sw, 0);
      c.a = r->label;
      if (c.usesKnown) c.uses &= ~cm;
      c.clob = r->clob; c.clobKnown = true;
      if (!r->emitted) { r->emitted = true; r->fn = F; cloneOrder.push_back(r); }
      changed = true;
    }
    if (changed) {
      Opt::run(code, runLevel, fnLvl(), backMask(fn), fn->frame > 0);
      peephole(code);
    }
  }

  static int actualFrame(const std::vector<Ins>& v) {
    for (size_t i = 0; i + 1 < v.size(); i++)
      if (v[i].kind == Ins::NORMAL && v[i].op == "PUSH" && v[i].a == "IX" && v[i + 1].kind == Ins::NORMAL && v[i + 1].op == "LD" && v[i + 1].a == "IX") {
        int x; if (Opt::parseNum(v[i + 1].b, x)) return (65536 - (x & 0xFFFF)) & 0xFFFF;
        return 0;
      }
    return 0;
  }

  // --opt-report: what a step did to the cost of the function (the weighted cost model before and after), recorded as a clean-up pass
  template <class F> void measured(bool rep, const char* name, F f) {
    if (!rep) { f(); return; }
    int b0 = 0, b1 = 0;
    const int t0 = Opt::weighted(code, &b0);
    f();
    const int t1 = Opt::weighted(code, &b1);
    if (t1 != t0 || b1 != b0) { Report::st().attribute = true; Report::pass(name, (long)t1 - t0, (long)b1 - b0); Report::st().attribute = false; }
  }

  void flushCode() {
    Timing::Scope timeFlush("clean-up of a function");
    { Timing::Scope t("peephole"); peephole(code); }
    const int runLevel = std::max(fnLvl(), maxStmtLvl);              // the clean-up works on the whole function: the highest level in it
    const bool rep = Report::on() && fn && fn->decl && !fn->label.empty();
    if (rep) {                                                       // --opt-report: the function as the code generator made it, before the clean-up passes
      Report::Fn& r = Report::fnOf(fn->label);
      r.name = fn->name; r.level = runLevel; r.at = Diag::at(fn->decl->tok ? fn->decl->tok->line : 0); r.measured = true;
      r.origT = Opt::weighted(code, &r.origB); r.origT1 = Opt::weighted(code, nullptr, true);
      r.frame0 = fn->frame;
      Report::st().curFn = fn->label;
    }
    if (runLevel >= 1) resolveClobbers();
    noteCloneSource(runLevel);
    if (runLevel >= 1) {
      // what a caller expects back: A / HL; interrupt, naked and hand named functions are entered and left by your own asm
      bool own = fn && (fn->isNaked || fn->isInterrupt || (fn->decl && fn->decl->bind.bound));
      Opt::M back = Opt::rA | Opt::rH | Opt::rL;                    // the value comes back in A (8 bit), HL (16 bit); nothing is expected from a void function
      if (fn && fn->ret && fn->ret->isVoid()) back = 0;
      else if (fn && fn->ret && fn->ret->isScalar() && fn->ret->width() == 1) back = Opt::rA;
      else if (fn && fn->ret && fn->ret->isScalar() && fn->ret->width() == 2) back = Opt::rH | Opt::rL;
      Report::st().attribute = rep;
      Opt::run(code, runLevel, fnLvl(), own ? Opt::REG8 : back, fn && fn->frame > 0 && !fn->isNaked && !fn->isInterrupt);
      Report::st().attribute = false;
      measured(rep, "peephole", [&] { Timing::Scope t("peephole"); peephole(code); });
    }
    if (runLevel >= 3) measured(rep, "constant-argument copies", [&] { Timing::Scope t("constant-argument copies"); cloneCalls(runLevel); });
    if (runLevel >= 3) measured(rep, "tail calls", [&] { Timing::Scope t("tail calls"); tailCalls(); });
    recordCloneSource();
    if (fn) { Timing::Scope t("cost model"); int b = 0; const int tt = weightedT(code, &b); fnCost[fn->label] = {tt, b}; }       // what the function costs (loop weighted T-states, bytes): Compile compares builds with and without a promotion
    if (fn && !fn->isNaked && !fn->isInterrupt && fn->frame > 0) fn->frame = actualFrame(code);          // --map: the frame the optimiser left (none when every slot moved to a register)
    if (rep) {
      Report::Fn& r = Report::fnOf(fn->label);
      r.finT = Opt::weighted(code, &r.finB); r.finT1 = Opt::weighted(code, nullptr, true); r.frame = fn->frame;
      for (auto& c : code) if (c.kind == Ins::NORMAL && (c.a.compare(0, 3, "(IX") == 0 || c.b.compare(0, 3, "(IX") == 0)) r.slots++;
      Report::st().curFn.clear();
      auto& ord = Report::st().cur->order;
      if (std::find(ord.begin(), ord.end(), fn->label) == ord.end()) ord.push_back(fn->label);
    }
    if (fn) {                                                         // what callers may rely on: B C D E H L that this code never writes survive the call
      fn->clobber = Opt::REG8 | Opt::IYB; fn->clobKnown = false;
      if (runLevel >= 1 && !fnShadow && !fn->isNaked && !fn->isInterrupt && !(fn->decl && fn->decl->bind.bound)) { fn->clobber = Opt::written(code); fn->clobKnown = true; }
    }
    if (regShadow) expandShadow();
    if (regIY) for (auto& c : code) if (c.kind == Ins::NORMAL) {         // `#pragma reg`: the real register names (see regName)
      c.a.erase(std::remove(c.a.begin(), c.a.end(), '~'), c.a.end());
      c.b.erase(std::remove(c.b.begin(), c.b.end(), '~'), c.b.end());
      undocumented(c);
    }
    Timing::Scope timeEmit("relax and text");
    relax(code);
    for (auto& c : code) {
      out += insText(c) + "\n";
      if (!opt.map) continue;                                                       // --map: the size of what is emitted
      switch (c.kind) {
        case Ins::LABEL: break;
        case Ins::RAW: { bool k = true; fnBytes += InsUtil::estimate(c.op, k); if (!k) fnApprox = true; break; }
        case Ins::NORMAL: { int s = InsUtil::size(c.op, c.a, c.b); if (s < 0) fnApprox = true; else fnBytes += s; break; }
        case Ins::BRANCH: fnBytes += c.op == "DJNZ" ? (c.isLong ? 4 : 2) : (c.isLong ? 3 : 2); break;
      }
    }
    code.clear();
  }

  // ---- --map: the report
  static std::string padL(const std::string& s, size_t w) { return s.size() >= w ? s : std::string(w - s.size(), ' ') + s; }
  static std::string padR(const std::string& s, size_t w) { return s.size() >= w ? s : s + std::string(w - s.size(), ' '); }

  // worst case stack the function needs: its frame, the saved IX, the return address, and the deepest callee. Library routines are not counted.
  int stackOf(FuncInfo* f, std::set<FuncInfo*>& path, bool& recursive) {
    if (!path.insert(f).second) { recursive = true; return 0; }
    int deepest = 0;
    for (auto* g : f->callees) if (g->defined) deepest = std::max(deepest, stackOf(g, path, recursive));
    path.erase(f);
    const bool framed = f->frame > 0 && !f->isNaked;
    return (framed ? f->frame + 2 : 0) + 2 + deepest;
  }

  std::string mapReport(const std::set<FuncInfo*>& live, const std::set<std::string>& rtDone, const std::vector<std::string>& asmIncludes) {
    (void)live;
    std::string r;
    char buf[160];
    auto hex = [&](uint32_t v) { snprintf(buf, sizeof buf, "0x%04X", v & 0xFFFF); return std::string(buf); };
    r += ";; zazy memory report" + (opt.source.empty() ? std::string() : " of " + opt.source) + "\n";
    r += ";; level -O" + std::to_string(opt.optLevel) + (opt.bare ? ", --bare" : "") + (useHeap ? ", globals in the heap" : ", globals at " + hex(opt.dataBase)) + "\n";

    // code
    r += "\n== CODE: what the compiler emitted, in the order it is assembled (offsets count from the first function)\n";
    r += "   '+' after a size: the function has hand written asm of a size that is not known here\n\n";
    r += "  offset    bytes  frame  stack  function\n";
    uint32_t total = mapHead;
    bool approxAll = mapHeadApprox;
    std::set<FuncInfo*> noPath;
    for (auto& m : mapFns) {
      bool rec = false;
      std::set<FuncInfo*> path;
      int st = stackOf(m.fi, path, rec);
      // is the function part of a call cycle?
      bool self = false;
      { std::set<FuncInfo*> seen; std::vector<FuncInfo*> work(m.fi->callees.begin(), m.fi->callees.end());
        while (!work.empty() && !self) { FuncInfo* g = work.back(); work.pop_back(); if (g == m.fi) { self = true; break; } if (g->defined && seen.insert(g).second) for (auto* h : g->callees) work.push_back(h); } }
      std::string flags = std::string(m.fi->isInterrupt ? " [interrupt]" : "") + (m.fi->isNaked ? " [naked]" : "") + (self ? " [recursive: the stack grows with the depth]" : rec ? " [calls recursive code]" : "");
      if (m.fi->clobKnown) {                                  // -O1 and up: the registers a caller cannot rely on
        std::string d;
        static const char* nm[7] = {"A", "B", "C", "D", "E", "H", "L"};
        const uint32_t k = m.fi->clobber;
        auto both = [&](int x, int y) { return (k & Opt::bitOf(x)) && (k & Opt::bitOf(y)); };
        if (k & Opt::bitOf(0)) d += " A";
        for (int i : {1, 3, 5}) {
          if (both(i, i + 1)) d += std::string(" ") + nm[i] + nm[i + 1];
          else { if (k & Opt::bitOf(i)) d += std::string(" ") + nm[i]; if (k & Opt::bitOf(i + 1)) d += std::string(" ") + nm[i + 1]; }
        }
        if (k & Opt::IYB) d += " IY";
        flags += "  [destroys:" + (d.empty() ? std::string(" nothing") : d) + "]";
      }
      r += "  " + hex(m.at) + "  " + padL(std::to_string(m.bytes) + (m.approx ? "+" : ""), 7) + "  " + padL(std::to_string(m.fi->frame), 5) + "  " + padL(std::to_string(st), 5) + "  " + m.fi->name +
           (m.fi->label != m.fi->name && m.fi->label != "@" + m.fi->name ? "  (" + m.fi->label + ")" : "") + flags + "\n";
      total += m.bytes; approxAll = approxAll || m.approx;
    }
    if (mapHead) r += "  head asm " + std::to_string(mapHead) + (mapHeadApprox ? "+" : "") + " bytes\n";
    r += "  total code: " + std::to_string(total) + (approxAll ? "+" : "") + " bytes\n";
    r += "  stack = worst case in bytes with the callees; library routines and interrupt pushes are not counted\n";

    // runtime
    r += "\n== RUNTIME ROUTINES linked in (built into the compiler)\n";
    uint32_t rtTotal = 0;
    bool rtApprox = false;
    for (auto& n : rtDone) {
      auto* rt = Runtime::find(n);
      if (!rt) continue;
      uint32_t b = 0; bool known = true;
      size_t p = 0;
      while (p <= rt->text.size()) {
        size_t e = rt->text.find('\n', p);
        if (e == std::string::npos) e = rt->text.size();
        b += InsUtil::estimate(rt->text.substr(p, e - p), known);
        p = e + 1;
      }
      rtTotal += b; rtApprox = rtApprox || !known;
      r += "  " + padL(std::to_string(b) + (known ? "" : "+"), 7) + "  " + n + "\n";
    }
    if (rtDone.empty()) r += "  (none)\n"; else r += "  total runtime: " + std::to_string(rtTotal) + (rtApprox ? "+" : "") + " bytes\n";
    if (!asmIncludes.empty()) {
      r += "  assembled from files (sizes are in the assembler's .sym):";
      for (auto& a : asmIncludes) if (!a.empty() && a[0] != '\x01') r += " " + a;
      r += "\n";
    }

    // data
    r += "\n== VARIABLES\n";
    uint32_t ram = 0, dataB = 0, bssB = 0, romB = 0;
    std::vector<std::string> wheres;
    size_t ww = 5, sw = 4;                                                            // column widths: the widest entry, so the table never shifts
    for (auto& v : mapVars) {
      std::string where = v.where;
      if (!useHeap && (where.compare(0, 5, ".data") == 0 || where.compare(0, 4, ".bss") == 0)) {
        uint32_t off = (uint32_t)std::stoul(where.substr(where.find('+') + 1));
        where += " (" + hex(opt.dataBase + off + (where[1] == 'b' ? dataSizeV : 0)) + ")";
      }
      ww = std::max(ww, where.size()); sw = std::max(sw, std::to_string(v.size).size());
      wheres.push_back(where);
    }
    r += "  " + padR("where", ww) + "  " + padL("size", sw) + "  name\n";
    size_t vi = 0;
    for (auto& v : mapVars) {
      const std::string& where = wheres[vi++];
      r += "  " + padR(where, ww) + "  " + padL(std::to_string(v.size), sw) + "  " + v.name + "\n";
      if (v.where.compare(0, 5, ".data") == 0) { dataB += v.size; ram += v.size; }
      else if (v.where.compare(0, 4, ".bss") == 0) { bssB += v.size; ram += v.size; }
      else if (v.where == "rom") romB += v.size;
    }
    if (mapVars.empty()) r += "  (none)\n";
    uint32_t strB = 0;
    for (auto& s : sema.strings) strB += (uint32_t)s.size() + 1;
    r += "\n  .data " + std::to_string(dataB) + " bytes (also kept as an image in ROM, copied at start up)   .bss " + std::to_string(bssB) + " bytes\n";
    r += "  read only data " + std::to_string(romB) + " bytes,  " + std::to_string(sema.strings.size()) + " string(s) " + std::to_string(strB) + " bytes\n";
    if (useHeap && needMem) r += "  the globals are taken from the heap at start up (" + std::to_string(dataB + bssB) + " bytes)\n";
    else if (!useHeap) r += "  RAM used by globals: " + hex(opt.dataBase) + " .. " + hex(opt.dataBase + dataB + bssB - (dataB + bssB ? 1 : 0)) + "\n";

    // totals
    r += "\n== TOTALS\n";
    r += "  program image (code + runtime + ROM data + .data image + strings): about " + std::to_string(total + rtTotal + romB + dataB + strB) + (approxAll || rtApprox ? "+" : "") + " bytes\n";
    r += "  RAM for globals: " + std::to_string(ram) + " bytes\n";
    int worst = 0; std::string worstName;
    for (auto& m : mapFns) {
      if (m.fi->name != "main" && m.fi->name != "setup") continue;
      bool rec = false; std::set<FuncInfo*> path;
      int st = stackOf(m.fi, path, rec);
      if (st > worst) { worst = st; worstName = m.fi->name; }
    }
    if (!worstName.empty()) r += "  stack: " + std::to_string(worst) + " bytes from " + worstName + " (library routines and interrupts come on top)\n";
    return r;
  }

  // ---- --map: what the report is made from
  struct MapFn { FuncInfo* fi; uint32_t at, bytes; bool approx; };
  struct MapVar { std::string name, where; uint32_t size; };
  std::vector<MapFn> mapFns;
  std::vector<MapVar> mapVars;
  uint32_t fnBytes = 0, mapOff = 0, mapHead = 0;
  bool fnApprox = false, mapHeadApprox = false;

  // a variable in BC' / DE' / HL' / B' .. L' (spelled ~BC' ...): the instruction is wrapped in EXX .. EXX, which swaps the bank
  // for its duration. EXX changes no flag and A is not part of the bank, so the other operand has to be A, an immediate value or
  // nothing (PUSH / POP carry a pair to and from the main bank through the stack): the code generator only writes those.
  void expandShadow() {
    std::vector<Ins> o;
    o.reserve(code.size());
    for (auto& c : code) {
      const bool sa = c.kind == Ins::NORMAL && shadowOpd(c.a), sb = c.kind == Ins::NORMAL && shadowOpd(c.b);
      if (!sa && !sb) { o.push_back(c); continue; }
      const std::string& other = sa ? c.b : c.a;
      const bool plain = other.empty() || other == "A" || (!InsUtil::isReg8(other) && !InsUtil::isReg16(other) && other[0] != '(' && !shadowOpd(other));
      if (!plain || (sa && sb)) internal("a register variable in the shadow bank cannot be used in '" + c.op + " " + c.a + (c.b.empty() ? "" : ", " + c.b) + "'");
      fnShadow = true;
      Ins e; e.kind = Ins::NORMAL; e.op = "EXX"; e.vol = c.vol;
      if (opt.comments) e.cmt = "Shadow bank on for " + (sa ? c.a : c.b).substr(1);
      Ins x = e; x.cmt = opt.comments ? "Back to the main bank" : "";
      Ins m = c;
      m.a.erase(std::remove(m.a.begin(), m.a.end(), '~'), m.a.end());
      m.b.erase(std::remove(m.b.begin(), m.b.end(), '~'), m.b.end());
      for (auto* s : {&m.a, &m.b}) if (!s->empty() && s->back() == '\'') s->pop_back();
      // two accesses in a row: the EXX that closes the first one and the one that opens the second cancel out
      if (!o.empty() && o.back().kind == Ins::NORMAL && o.back().op == "EXX" && !o.back().vol && !e.vol) o.pop_back();
      else o.push_back(e);
      o.push_back(m); o.push_back(x);
    }
    code.swap(o);
  }
  bool fnShadow = false;                                 // the function being emitted uses a shadow register variable

  // IYH / IYL and EX (SP),IX: opcodes the assembler has no mnemonic for, written as the bytes with the instruction as the comment
  void undocumented(Ins& c) {
    static const std::map<std::string, int> r8 = {{"B", 0}, {"C", 1}, {"D", 2}, {"E", 3}, {"A", 7}};
    auto half = [](const std::string& x) { return x == "IYH" ? 4 : x == "IYL" ? 5 : -1; };
    auto hex = [](int v) { char b[8]; snprintf(b, sizeof b, "0x%02X", v & 0xFF); return std::string(b); };
    std::vector<std::string> bytes;
    int ha = half(c.a), hb = half(c.b);
    const std::string& o = c.op;
    if (o == "EX" && c.a == "(SP)" && c.b == "IX") bytes = {"0xDD", "0xE3"};
    else if (ha < 0 && hb < 0) return;
    else if (o == "LD" && ha >= 0 && r8.count(c.b)) bytes = {"0xFD", hex(0x40 | (ha << 3) | r8.at(c.b))};
    else if (o == "LD" && ha >= 0 && hb < 0) bytes = {"0xFD", hex(ha == 4 ? 0x26 : 0x2E), c.b};
    else if (o == "LD" && hb >= 0 && r8.count(c.a)) bytes = {"0xFD", hex(0x40 | (r8.at(c.a) << 3) | hb)};
    else if ((o == "INC" || o == "DEC") && ha >= 0) bytes = {"0xFD", hex((o == "INC" ? 0x04 : 0x05) | (ha << 3))};
    else {
      static const std::map<std::string, int> alu = {{"ADD", 0x80}, {"ADC", 0x88}, {"SUB", 0x90}, {"SBC", 0x98}, {"AND", 0xA0}, {"XOR", 0xA8}, {"OR", 0xB0}, {"CP", 0xB8}};
      auto it = alu.find(o);
      bool acc = o == "ADD" || o == "ADC" || o == "SBC";
      int h = acc ? (c.a == "A" ? hb : -1) : ha;
      if (it == alu.end() || h < 0) internal("IYH / IYL cannot be used as '" + o + " " + c.a + (c.b.empty() ? "" : ", " + c.b) + "'");
      bytes = {"0xFD", hex(it->second | h)};
    }
    std::string text = c.op + (c.a.empty() ? "" : " " + c.a) + (c.b.empty() ? "" : ", " + c.b);
    c.cmt = text + (c.cmt.empty() ? "" : "  " + c.cmt);
    c.op = "DB"; c.b.clear(); c.a.clear();
    for (size_t i = 0; i < bytes.size(); i++) c.a += (i ? ", " : "") + bytes[i];
  }

  // ---- what a callee destroys (-O1 and up): the register contract of an extern binding, the code of a function that is generated already
  //      (callees are generated before their callers, see generate()), the routines of Runtime.h, the compiler's own RST 0x20
  std::map<std::string, uint32_t> rtClobCache;
  uint32_t rtClobber(const std::string& name, int depth = 0) {
    static const uint32_t ALLB = Opt::REG8 | Opt::IYB;
    auto it = rtClobCache.find(name);
    if (it != rtClobCache.end()) return it->second;
    const Runtime::Routine* r = Runtime::find(name);
    if (!r || depth > 8) return ALLB;
    rtClobCache[name] = ALLB;                                                      // a cycle (should not exist) stays "everything"
    std::vector<Ins> v;
    size_t p = 0;
    uint32_t m = 0;
    while (p <= r->text.size()) {
      size_t e = r->text.find('\n', p);
      if (e == std::string::npos) e = r->text.size();
      std::string ln = r->text.substr(p, e - p);
      p = e + 1;
      size_t sc = ln.find(';');
      if (sc != std::string::npos) ln.erase(sc);
      ln = Trim(ln);
      if (ln.empty() || ln.back() == ':') continue;
      size_t sp = ln.find_first_of(" \t");
      Ins c;
      c.op = sp == std::string::npos ? ln : ln.substr(0, sp);
      std::string rest = sp == std::string::npos ? "" : Trim(ln.substr(sp));
      size_t cm = rest.find(',');
      c.a = cm == std::string::npos ? rest : Trim(rest.substr(0, cm));
      if (cm != std::string::npos) c.b = Trim(rest.substr(cm + 1));
      if (c.op == "JR" || c.op == "JP" || c.op == "DJNZ") {
        if (c.a == "(HL)" || c.a == "(IX)" || c.a == "(IY)") return rtClobCache[name] = ALLB;
        c.kind = Ins::BRANCH;
        if (c.op == "DJNZ") { c.b = c.a; c.a.clear(); } else if (c.b.empty()) { c.b = c.a; c.a.clear(); }
        v.push_back(c);
        continue;
      }
      if (c.op == "CALL") {
        std::string lbl = c.b.empty() ? c.a : c.b;
        c.clob = rtClobber(lbl, depth + 1);
        c.clobKnown = true;
      }
      v.push_back(c);
    }
    m = Opt::written(v);
    return rtClobCache[name] = m;
  }

  std::map<std::string, FuncInfo*> funcByLabel;
  // the registers the callee of a CALL / RST may destroy; false = not known
  bool callClobber(const Ins& c, uint32_t& m) {
    if (c.kind != Ins::NORMAL || (c.op != "CALL" && c.op != "RST")) return false;
    if (c.clobKnown) { m = c.clob; return true; }
    if (c.op == "RST" && opt.bare) {                                               // --bare writes the vectors itself (see generate()): their code is known
      const long v = strtol(c.a.c_str(), nullptr, 0);
      if (v == 0x10) { m = 0; return true; }                                       // OUT (0),A
      if (v == 0x18 || v == 0x20) { m = Opt::rA | Opt::rH | Opt::rL; return true; }  // LD A,(HL) ... INC HL
    }
    if (funcByLabel.empty()) for (auto* f : sema.funcs) if (!f->label.empty()) funcByLabel[f->label] = f;
    const std::string label = c.op == "RST" ? "RST " + c.a : (c.b.empty() ? c.a : c.b);
    if (c.op == "CALL" && !c.b.empty()) return false;                              // a conditional call
    auto it = funcByLabel.find(label);
    if (it != funcByLabel.end()) {
      FuncInfo* f = it->second;
      if (f->decl && f->decl->bind.bound) {
        const auto& bd = f->decl->bind;
        if (!bd.hasClobber) return false;
        uint32_t k = 0;
        auto add = [&](const std::string& n) {
          for (char ch : n) { int ri = Opt::regIndex(std::string(1, ch)); if (ri >= 0) k |= Opt::bitOf(ri); }       // AF BC DE HL and the single names
          if (n.find("IY") != std::string::npos) k |= Opt::IYB;
        };
        for (auto& n : bd.clobber) add(n);
        if (!bd.out.empty()) add(bd.out);
        m = k; return true;
      }
      if (f->defined && f->clobKnown) { m = f->clobber; return true; }
      return false;
    }
    if (c.op == "CALL" && (label.compare(0, 4, "@ZZ_") == 0 || label.compare(0, 5, "@ZZC_") == 0) && Runtime::find(label)) { m = rtClobber(label); return true; }
    return false;
  }
  void resolveClobbers() {
    for (auto& c : code) {
      uint32_t m;
      if (c.op == "RST" && c.a == "0x20" && c.cmt.compare(0, 9, "Load the ") == 0) { c.clob = Opt::rA | Opt::rH | Opt::rL; c.clobKnown = true; continue; }   // the compiler's own word load
      if (callClobber(c, m)) { c.clob = m; c.clobKnown = true; }
    }
  }

  // register pairs touched by code[from..]: operands name them; calls, raw asm and block instructions imply more
  std::set<std::string> interruptRegs(size_t from) {
    std::set<std::string> r{"AF"};                          // the flags are almost always changed
    auto addName = [&](const std::string& n) {
      static const std::map<std::string, std::string> m = {
        {"A", "AF"}, {"F", "AF"}, {"AF", "AF"}, {"B", "BC"}, {"C", "BC"}, {"BC", "BC"}, {"D", "DE"}, {"E", "DE"}, {"DE", "DE"},
        {"H", "HL"}, {"L", "HL"}, {"HL", "HL"}, {"IY", "IY"}, {"IYH", "IY"}, {"IYL", "IY"}, {"IX", "IX"}};
      auto it = m.find(n);
      if (it != m.end()) r.insert(it->second);
    };
    auto scan = [&](const std::string& s) {                  // identifiers inside an operand: "(IX+3)", "(HL)", "AF'"
      std::string w;
      for (size_t i = 0; i <= s.size(); i++) {
        char ch = i < s.size() ? s[i] : ' ';
        if (isalnum((unsigned char)ch) || ch == '\'') w += ch;
        else { if (!w.empty()) addName(w); w.clear(); }
      }
    };
    for (size_t i = from; i < code.size(); i++) {
      const Ins& c = code[i];
      if (c.kind == Ins::RAW) { std::set<std::string> all{"AF", "BC", "DE", "HL", "IY"}; if (!(fn->frame > 0)) all.insert("IX"); return all; }
      if (c.kind == Ins::LABEL) continue;
      if (c.kind == Ins::BRANCH) { if (c.op == "DJNZ") r.insert("BC"); continue; }
      const std::string& o = c.op;
      if (fnLvl() >= 1) {                                      // -O1 and up: a callee that is known destroys only what its code writes
        uint32_t m;
        if (callClobber(c, m)) {
          static const char* nm[7] = {"A", "B", "C", "D", "E", "H", "L"};
          for (int i = 0; i < 7; i++) if (m & Opt::bitOf(i)) addName(nm[i]);
          if (m & Opt::IYB) r.insert("IY");
          continue;
        }
      }
      if (o == "CALL" || o == "RST") {                         // a bound routine says what it destroys
        const FuncInfo* callee = nullptr;
        for (auto* f : sema.funcs) if (f->label == (o == "CALL" ? c.a : o + " " + c.a)) callee = f;
        if (callee && callee->decl && callee->decl->bind.bound && callee->decl->bind.hasClobber) {
          for (auto& n : callee->decl->bind.clobber) addName(n);
          if (callee->decl->bind.out != "") addName(callee->decl->bind.out);
          continue;
        }
      }
      if (o == "CALL" || o == "RST" || o == "EXX" || (o == "EX" && (c.a == "AF" || c.b == "AF'"))) { r.insert("BC"); r.insert("DE"); r.insert("HL"); r.insert("IY"); continue; }
      if (o == "LDIR" || o == "LDDR" || o == "LDI" || o == "LDD" || o == "CPIR" || o == "CPDR" || o == "CPI" || o == "CPD" ||
          o == "INIR" || o == "INDR" || o == "OTIR" || o == "OTDR" || o == "INI" || o == "IND" || o == "OUTI" || o == "OUTD") { r.insert("BC"); r.insert("DE"); r.insert("HL"); continue; }
      if (o == "DAA" || o == "CPL" || o == "NEG" || o == "RLA" || o == "RRA" || o == "RLCA" || o == "RRCA") continue;
      if (o == "SUB" || o == "AND" || o == "OR" || o == "XOR" || o == "CP") { scan(c.a); continue; }
      scan(c.a); scan(c.b);
    }
    if (fn->frame > 0) r.erase("IX");                      // the frame prologue saves it already
    return r;
  }

  void emitFunc(Decl::Func* d) {
    fn = d->info;
    stmtLvl = -1; maxStmtLvl = -1;
    fnBase = fn->label[0] == '@' ? fn->label.substr(1) : fn->label;
    lblSeq = 0;
    retLabel = "@" + fnBase + "__ret";
    breakL.clear(); contL.clear();
    code.clear();
    fnBytes = 0; fnApprox = false; fnShadow = false;

    out += ";;\n;; func " + signature(d) + ";\n";
    if (!d->isNaked) {
      for (size_t i = 0; i < d->params.size(); i++)
        out += ";;   arg " + std::to_string(i + 1) + " " + d->params[i].name + " -- reg " + (W(d->params[i].type) == 3 ? (i == 0 ? "A:HL" : "C:DE") : slotReg((int)i, W(d->params[i].type))) + "\n";
      if (!d->ret->isVoid()) out += std::string(";;   ret -- reg ") + (W(d->ret) == 3 ? "A:HL" : W(d->ret) == 1 ? "A" : "HL") + "\n";
    }
    L(fn->label);
    if (fn->name == "setup" && needInit) I("CALL", "@ZZ_INIT", "", "Initialize global variables");
    size_t saveAt = code.size();                 // interrupt: the register saves are inserted here afterwards

    bool framed = fn->frame > 0 && !d->isNaked;
    if (framed) {
      I("PUSH", "IX", "", "Save the frame ptr of the caller");
      I("LD", "IX", hex16(-fn->frame), "Reserve " + std::to_string(fn->frame) + " byte(s) for the frame");
      I("ADD", "IX", "SP");
      I("LD", "SP", "IX");
      for (size_t i = 0; i < fn->params.size(); i++) {
        Symbol* s = fn->params[i];
        int w = W(s->type);
        std::string r = slotReg((int)i, w);
        if (w == 3) {
          if (i == 0) { I("LD", idx(s->off), "L"); I("LD", idx(s->off + 1), "H"); I("LD", idx(s->off + 2), "A"); }
          else { I("LD", idx(s->off), "E"); I("LD", idx(s->off + 1), "D"); I("LD", idx(s->off + 2), "C"); }
        }
        else if (w == 1) I("LD", idx(s->off), r);
        else {
          static const std::map<std::string, std::pair<std::string, std::string>> lh = {{"HL", {"L", "H"}}, {"DE", {"E", "D"}}, {"BC", {"C", "B"}}};
          I("LD", idx(s->off), lh.at(r).first); I("LD", idx(s->off + 1), lh.at(r).second);
        }
      }
    }

    genStmt(d->body.get());

    if (framed || fn->isInterrupt) L(retLabel);
    if (framed) {
      int fr = fn->frame;
      if (fr <= 8) {
        for (int i = 0; i + 1 < fr; i += 2) I("POP", "BC");
        if (fr & 1) I("INC", "SP");
      } else {
        I("LD", "IX", n16(fr));
        I("ADD", "IX", "SP");
        I("LD", "SP", "IX");
      }
      I("POP", "IX", "", "Restore the frame ptr of the caller");
    }
    if (fn->isInterrupt) {
      // which register pairs can the body disturb? calls and raw asm can disturb all of them
      std::set<std::string> save = interruptRegs(saveAt);
      if (regIY) save.erase("IY");                       // a variable lives there: a handler's change of it is meant to stay
      std::vector<Ins> pre, post;
      static const char* order[] = {"AF", "BC", "DE", "HL", "IX", "IY"};
      for (const char* r : order) {
        if (!save.count(r)) continue;
        Ins p; p.op = "PUSH"; p.a = r; if (opt.comments && std::string(r) == "AF") p.cmt = "Save the registers the handler touches";
        pre.push_back(p);
        Ins q; q.op = "POP"; q.a = r; post.insert(post.begin(), q);
      }
      if (!post.empty() && opt.comments) post.front().cmt = "Restore the registers of the interrupted code";
      code.insert(code.begin() + saveAt, pre.begin(), pre.end());
      code.insert(code.end(), post.begin(), post.end());
    }
    if (!d->isNaked) I("RET");
    flushCode();
    out += "\n";
    fn->usesShadow = fnShadow;
  }

  // ======================================================================== data
  struct DItem { bool word; std::string text; int32_t v; };

  static std::string quoteBytes(const std::string& s, size_t from, size_t to) {
    std::string r;
    for (size_t i = from; i < to; i++) {
      unsigned char c = s[i];
      if (c >= 32 && c < 127 && c != '"' && c != '\\') r += (char)c; else return "";
    }
    return r;
  }

  // collect initializer bytes of an object
  void initItems(Type* t, Expression* init, std::vector<DItem>& items) {
    if (!init) { for (uint32_t i = 0; i < t->size(); i++) items.push_back({false, "", 0}); return; }
    if (auto* lst = as<Expr::Array>(init)) {
      if (t->isArray()) {
        for (uint32_t i = 0; i < t->count; i++) initItems(t->base, i < lst->elems.size() ? lst->elems[i].get() : nullptr, items);
      } else if (t->isStruct() && t->sdef->isUnion) {
        auto& m = t->sdef->members[lst->member];
        size_t before = items.size();
        if (m.bitWidth) {                                                       // a bit-field of a union: the value shifted into its unit
          int32_t cv = lst->elems.empty() || !lst->elems[0]->isConst ? 0 : lst->elems[0]->cv;
          uint32_t v = ((uint32_t)cv & ((1u << m.bitWidth) - 1)) << m.bitOff;
          for (uint32_t k = 0; k < m.type->size(); k++) items.push_back({false, "", (int32_t)((v >> (8 * k)) & 0xFF)});
        } else
        initItems(m.type, lst->elems.empty() ? nullptr : lst->elems[0].get(), items);
        size_t have = 0;
        for (size_t i = before; i < items.size(); i++) have += items[i].word ? 2 : 1;
        for (; have < t->size(); have++) items.push_back({false, "", 0});
      } else if (t->isStruct() && t->sdef->hasBits) {
        // bit-fields share bytes: build the bytes of the struct, members placed at their offsets
        const uint32_t n = t->size();
        std::vector<DItem> bytes(n, DItem{false, "", 0});
        std::vector<char> skip(n, 0);
        for (size_t i = 0; i < t->sdef->members.size() && i < lst->elems.size(); i++) {
          const Member& m = t->sdef->members[i];
          if (!lst->elems[i]) continue;
          if (m.bitWidth) {
            uint32_t unit = 0;
            for (uint32_t k = 0; k < m.type->size(); k++) unit |= (uint32_t)bytes[m.offset + k].v << (8 * k);
            const uint32_t mask = ((1u << m.bitWidth) - 1) << m.bitOff;
            int32_t cv = lst->elems[i]->isConst ? lst->elems[i]->cv : 0;
            unit = (unit & ~mask) | (((uint32_t)cv << m.bitOff) & mask);
            for (uint32_t k = 0; k < m.type->size(); k++) bytes[m.offset + k].v = (int32_t)((unit >> (8 * k)) & 0xFF);
          } else {
            std::vector<DItem> tmp;
            initItems(m.type, lst->elems[i].get(), tmp);
            uint32_t pos = m.offset;
            for (auto& it : tmp) { bytes[pos] = it; if (it.word) { skip[pos + 1] = 1; pos += 2; } else pos++; }
          }
        }
        for (uint32_t k = 0; k < n; k++) if (!skip[k]) items.push_back(bytes[k]);
      } else if (t->isStruct()) {
        for (size_t i = 0; i < t->sdef->members.size(); i++) initItems(t->sdef->members[i].type, i < lst->elems.size() ? lst->elems[i].get() : nullptr, items);
      } else initItems(t, lst->elems[0].get(), items);
      return;
    }
    if (t->isArray()) {                                 // string into char array
      auto* lit = as<Expr::Literal>(init);
      for (uint32_t i = 0; i < t->count; i++) items.push_back({false, "", i < lit->bytes.size() ? (unsigned char)lit->bytes[i] : 0});
      return;
    }
    std::string txt;
    int w = W(t);
    if (init->fconst && t->kind == Type::F24) {
      uint32_t b = Float::toF24(init->fv);
      items.push_back({false, "", (int32_t)(b & 0xFF)}); items.push_back({false, "", (int32_t)((b >> 8) & 0xFF)}); items.push_back({false, "", (int32_t)(b >> 16)});
      return;
    }
    if (init->isConst) { items.push_back({w == 2, "", init->cv}); if (w == 2) items.back().v &= 0xFFFF; else items.back().v &= 0xFF; return; }
    if (addrConst(init, txt)) { items.push_back({true, txt, 0}); return; }
    // address + constant offset
    if (auto* b = as<Expr::Binary>(stripGroup(init))) {
      std::string t1;
      if (addrConst(b->l.get(), t1) && b->r->isConst) { items.push_back({true, t1 + (b->op == OP_MINUS ? "-" : "+") + std::to_string(b->r->cv), 0}); return; }
    }
    internal("initializer is not constant");
  }

  void printItems(const std::vector<DItem>& items) {
    size_t i = 0;
    while (i < items.size()) {
      if (items[i].word) {
        std::string line = "  DW ";
        size_t cnt = 0;
        while (i < items.size() && items[i].word && cnt < 8) {
          if (cnt) line += ", ";
          line += items[i].text.empty() ? n16(items[i].v) : items[i].text;
          i++; cnt++;
        }
        out += line + "\n";
      } else {
        std::string line = "  DB ";
        size_t cnt = 0;
        while (i < items.size() && !items[i].word && cnt < 16) {
          if (cnt) line += ", ";
          line += n8(items[i].v);
          i++; cnt++;
        }
        out += line + "\n";
      }
    }
  }

  void emitStrings() {
    for (size_t i = 0; i < sema.strings.size(); i++) {
      const std::string& s = sema.strings[i];
      out += "_zs" + std::to_string(i) + ":\n";
      // printable runs as "text", everything else as numbers; the assembler reader must never see INCLUDE / MACRO / ENDM inside text
      std::string line = "  DB ";
      std::string run;
      bool first = true;
      auto flushRun = [&]() {
        if (run.empty()) return;
        line += (first ? "" : ", ") + std::string("\"") + run + "\"";
        first = false; run.clear();
      };
      for (size_t k = 0; k < s.size(); k++) {
        unsigned char c = s[k];
        bool printable = c >= 32 && c < 127 && c != '"' && c != '\\';
        if (printable) {
          run += (char)c;
          for (const char* bad : {"INCLUDE", "MACRO", "ENDM"}) {
            std::string b = bad;
            if (run.size() >= b.size() && run.compare(run.size() - b.size(), b.size(), b) == 0) {
              run.pop_back();
              flushRun();
              line += (first ? "" : ", ") + std::to_string((int)c); first = false;
            }
          }
        } else { flushRun(); line += (first ? "" : ", ") + n8(c); first = false; }
        if (line.size() > 100) { flushRun(); out += line + "\n"; line = "  DB "; first = true; }
      }
      flushRun();
      line += (first ? "" : ", ") + std::string("0");
      out += line + "\n";
    }
  }

  std::string equText;

  void emitGlobals() {
    // ROM objects and RAM layout
    std::vector<Symbol*> rom, data, bss;
    for (auto* s : sema.globals) {
      if (s->hasAddr || s->isExtern || !s->reg.empty()) continue;
      Decl::Var* v = s->var;
      if (s->isConst) rom.push_back(s);
      else if (v && v->init) data.push_back(s);
      else bss.push_back(s);
    }
    std::string romKeep;
    romKeep.swap(out);
    for (auto* s : sema.globals) if (s->hasAddr) {
      equText += s->label + " EQU " + hex16((int)s->addr) + "\n";
      if (opt.map) mapVars.push_back({s->name, "__at " + hex16((int)s->addr), s->type->size()});
    }
    if (opt.map) for (auto* s : sema.globals) if (!s->reg.empty()) mapVars.push_back({s->name, "register " + s->reg, (uint32_t)(s->reg == "IY" ? 2 : 1)});

    if (!rom.empty()) out += "\n;; Read only data\n";
    for (auto* s : rom) {
      out += s->label + ":\n";
      std::vector<DItem> it;
      initItems(s->type, s->var ? s->var->init.get() : nullptr, it);
      printItems(it);
      if (opt.map) mapVars.push_back({s->name, "rom", s->type->size()});
    }

    uint32_t off = 0;
    std::vector<DItem> image;
    // heap mode: the first _MALLOC of an empty heap returns the address right after the header of the first block; @ZZ_INIT
    // asks for the memory and checks that it gets exactly that address, so nothing else can be handed out on top of the globals
    if (!(useHeap && !needMem)) equText += useHeap ? "ZZ_DATA EQU MEMORY_SRAM_ADDR+MEMORY_BLK_HDR\n" : "ZZ_DATA EQU " + hex16((int)opt.dataBase) + "\n";
    for (auto* s : data) {
      if (opt.map) mapVars.push_back({s->name, ".data +" + std::to_string(off), s->type->size()});
      equText += s->label + " EQU ZZ_DATA+" + std::to_string(off) + "\n";
      initItems(s->type, s->var->init.get(), image);
      off += s->type->size();
    }
    uint32_t dataSize = off;
    if (!(useHeap && !needMem)) equText += "ZZ_BSS EQU ZZ_DATA+" + std::to_string(dataSize) + "\n";
    off = 0;
    for (auto* s : bss) {
      if (opt.map) mapVars.push_back({s->name, ".bss +" + std::to_string(off), std::max<uint32_t>(1, s->type->size())});
      equText += s->label + " EQU ZZ_BSS+" + std::to_string(off) + "\n";
      off += std::max<uint32_t>(1, s->type->size());
    }
    bssSize = off;
    dataSizeV = dataSize;
    if (dataSize) { out += "ZZ_DATA_IMG:\n"; printItems(image); }
    (void)romKeep;
  }

  uint32_t bssSize = 0, dataSizeV = 0;

  void emitInitRoutine() {
    out += useHeap && needMem
      ? ";;\n;; proc ZZ_INIT() -> void;\n;;   Allocate the memory of the globals (_MALLOC), zero the .bss, copy the initial values of the globals from ROM to RAM\n@ZZ_INIT:\n"
      : ";;\n;; proc ZZ_INIT() -> void;\n;;   Zero the .bss, copy the initial values of the globals from ROM to RAM\n@ZZ_INIT:\n";
    if (useHeap && needMem) {
      out += "  LD HL, " + n16((int)(dataSizeV + bssSize)) + "          ; Bytes that the globals need\n"
             "  CALL _MALLOC          ; Reserve them in the heap, nobody else gets this memory\n"
             "  LD DE, ZZ_DATA        ; The address that the globals are assembled at\n"
             "  OR A                  ; Clear the carry\n"
             "  SBC HL, DE            ; _MALLOC must have returned exactly that address (HL = 0 then)\n"
             "  JR NZ, @ZZ_INIT_fail-$; It did not: @MINIT was not called before SETUP, or the heap is too small\n";
    }
    if (dataSizeV) {
      out += "  LD HL, ZZ_DATA_IMG\n  LD DE, ZZ_DATA\n  LD BC, " + n16((int)dataSizeV) + "\n  LDIR\n";
    }
    if (bssSize) {
      out += "  LD HL, ZZ_BSS\n  XOR A\n";
      if (bssSize == 1) out += "  LD (HL), A\n";
      else out += "  LD (HL), A\n  LD D, H\n  LD E, L\n  INC DE\n  LD BC, " + n16((int)bssSize - 1) + "\n  LDIR\n";
    }
    // variables in registers (#pragma reg): the start value, 0 without an initializer
    for (auto* s : sema.globals) {
      if (s->reg.empty()) continue;
      std::string val = "0";
      if (s->var && s->var->init) {
        std::vector<DItem> it;
        initItems(s->type, s->var->init.get(), it);
        val = it[0].text.empty() ? (s->reg == "IY" || (s->reg.size() == 3 && isShadow(s->reg)) ? n16(it[0].v) : n8(it[0].v)) : it[0].text;
      }
      if (isShadow(s->reg)) {
        std::string real = s->reg.substr(0, s->reg.size() - 1);
        out += "  EXX                   ; " + s->name + " lives in " + s->reg + "\n  LD " + real + ", " + val + "\n  EXX\n";
      }
      else if (s->reg == "IY") out += "  LD IY, " + val + "          ; " + s->name + " lives in IY\n";
      else out += std::string("  DB 0xFD, ") + (s->reg == "IYH" ? "0x26" : "0x2E") + ", " + val + "      ; LD " + s->reg + ", " + val + "  (" + s->name + " lives in " + s->reg + ")\n";
    }
    out += "  RET\n";
    if (useHeap && needMem) out += "\n@ZZ_INIT_fail:\n  HALT\n  JR @ZZ_INIT_fail-$\n";
    out += "\n";
  }
};

// one entry of asmIncludes: an INCLUDE of a .z80 file, or (\x01 prefix) a verbatim line such as `DEFINE NAME`
static inline std::string asmLine(const std::string& a) {
  return !a.empty() && a[0] == '\x01' ? a.substr(1) + "\n" : "INCLUDE \"" + a + "\"\n";
}

inline std::string Codegen::generate(std::vector<stmt_t>& prog, const std::vector<std::string>& asmIncludes) {
  out.clear();
  needInit = false;
  useHeap = opt.heap == 1 || (opt.heap == -1 && !opt.bare);
  needMem = regIY = regShadow = false;
  for (auto* s : sema.globals) {
    if (!s->reg.empty()) { if (isShadow(s->reg)) regShadow = true; else regIY = true; needInit = true; continue; }          // lives in a register, @ZZ_INIT loads its start value
    if (s->hasAddr || s->isExtern || s->isConst) continue;
    needInit = true; needMem = true;
  }
  for (auto& st : prog) {
    if (auto* f = as<Decl::Func>(st.get())) {
      if (f->body && f->name == "setup") hasSetup = true;
      if (f->body && f->name == "main") hasMain = true;
    }
  }

  // -O1: only functions reachable from an entry point are emitted.  -O0: every non-static function is an entry point,
  // a static one is emitted when something that is emitted can reach it (a header full of statics costs nothing)
  std::set<FuncInfo*> live;
  {
    std::vector<FuncInfo*> work;
    auto root = [&](FuncInfo* f) { if (live.insert(f).second) work.push_back(f); };
    for (auto* f : sema.funcs) {
      if (!f->defined) continue;
      bool entry = f->name == "main" || f->name == "setup" || f->isUsedMark || f->isInterrupt || f->rootRef ||
                   (f->decl && f->decl->bind.bound);    // named entry points are called from asm
      if (levelOf(f) == 0 && !f->isStatic) entry = true;
      if (entry) root(f);
    }
    while (!work.empty()) {
      FuncInfo* f = work.back(); work.pop_back();
      for (auto* g : f->callees) root(g);
    }
  }

  std::string body;                                  // everything after the header
  std::string saved;
  saved.swap(out);

  // -O1 and up: a function is generated after the functions it calls, so that a call knows which registers the callee
  // destroys (see callClobber). The text is put back in source order below. A call that closes a cycle assumes everything.
  std::map<Decl::Func*, std::string> fnText;
  std::map<Decl::Func*, std::pair<uint32_t, bool>> fnSize;
  std::set<Decl::Func*> dropped;
  std::vector<CloneOut> cloneOuts;
  {
    std::vector<Decl::Func*> order;
    std::set<FuncInfo*> seen;
    std::function<void(Decl::Func*)> visit = [&](Decl::Func* f) {
      if (!seen.insert(f->info).second) return;
      for (auto* g : f->info->callees)
        if (g->defined && g->decl && g->decl->body && g->decl->info && live.count(g)) visit(g->decl);
      order.push_back(f);
    };
    for (auto& st : prog)
      if (auto* f = as<Decl::Func>(st.get())) if (f->body && f->info && live.count(f->info)) visit(f);
    for (auto* f : order) {
      out.clear();
      Timing::Scope timeFn("functions");
      emitFunc(f);
      fnText[f] = out; fnSize[f] = {fnBytes, fnApprox};
    }
    out.clear();
    // the copies for constant arguments: rendered once all the functions are known
    for (auto* r : cloneOrder) {
      CloneOut co;
      cloneInfos.emplace_back();
      FuncInfo* fi = &cloneInfos.back();
      fi->name = r->label.substr(1); fi->label = r->label; fi->defined = true; fi->frame = actualFrame(r->code); fi->callees = r->fn->callees;
      fi->clobber = r->clob; fi->clobKnown = true; fi->type = r->fn->type; fi->ret = r->fn->ret;
      relax(r->code);
      co.fi = fi; co.bytes = 0; co.approx = false;
      co.text = ";;\n;; func " + r->name + ": a copy of it for constant arguments (" + r->label + ")\n";
      for (auto& c : r->code) {
        co.text += insText(c) + "\n";
        if (c.kind == Ins::NORMAL) { int sz = InsUtil::size(c.op, c.a, c.b); if (sz < 0) co.approx = true; else co.bytes += sz; }
        else if (c.kind == Ins::BRANCH) co.bytes += c.op == "DJNZ" ? (c.isLong ? 4 : 2) : (c.isLong ? 3 : 2);
      }
      co.text += "\n";
      cloneOuts.push_back(co);
    }
    // -O3: a function whose every call went to a copy with constant arguments is not needed itself any more
    for (auto* f : order) {
      FuncInfo* F = f->info;
      if (!cloneCount.count(F) || cloneCount[F] == 0 || F->rootRef || F->isUsedMark || F->name == "main" || F->name == "setup" || F->isInterrupt || F->isNaked) continue;
      bool used = false;
      for (auto* g : order) {
        if (g == f) continue;
        const std::string& t = fnText[g];
        size_t p = 0;
        while (!used && (p = t.find(F->label, p)) != std::string::npos) {
          size_t e = p + F->label.size();
          if (e >= t.size() || !(IsAlphaDigit(t[e]) || t[e] == '_')) used = true;
          p = e;
        }
        if (used) break;
      }
      for (auto& co : cloneOuts) {
        if (used) break;
        size_t p = 0;
        while (!used && (p = co.text.find(F->label, p)) != std::string::npos) {
          size_t e = p + F->label.size();
          if (e >= co.text.size() || !(IsAlphaDigit(co.text[e]) || co.text[e] == '_')) used = true;
          p = e;
        }
      }
      if (!used) dropped.insert(f);
    }
  }

  // functions and head asm in source order
  for (auto& st : prog) {
    if (auto* f = as<Decl::Func>(st.get())) {
      if (!f->body || !f->info) continue;
      if (!live.count(f->info)) continue;
      if (dropped.count(f)) continue;
      out += fnText[f];
      if (opt.map) { mapFns.push_back({f->info, mapOff, fnSize[f].first, fnSize[f].second}); mapOff += fnSize[f].first; }
    } else if (auto* a = as<Stmt::Asm>(st.get())) {
      code.clear();
      genAsm(a);
      for (auto& c : code) {
        out += c.op + "\n";
        if (opt.map) { bool k = true; int n = InsUtil::estimate(c.op, k); mapHead += n; mapOff += n; if (!k) mapHeadApprox = true; }
      }
      code.clear();
      out += "\n";
    }
  }
  for (auto& co : cloneOuts) {
    out += co.text;
    if (opt.map) { mapFns.push_back({co.fi, mapOff, co.bytes, co.approx}); mapOff += co.bytes; }
  }
  if (regShadow) {                                   // an interrupt between the two EXX of an access would see the wrong bank
    for (auto* f : sema.funcs) {
      if (!f->isInterrupt || !f->defined || !live.count(f)) continue;
      std::set<FuncInfo*> seen;
      std::vector<FuncInfo*> work{f};
      while (!work.empty()) {
        FuncInfo* g = work.back(); work.pop_back();
        if (!seen.insert(g).second) continue;
        if (g->usesShadow) {
          const std::string where = g->decl && g->decl->tok ? Diag::where(g->decl->tok->line, g->decl->tok->col) : f->name;
          throw std::runtime_error(where + ": error: '" + g->name + "' uses a variable in a shadow register (#pragma reg BC' ...)" +
                                   (g == f ? ", and it is an interrupt handler" : " and is called from the interrupt handler '" + f->name + "'") +
                                   ": an interrupt that arrives between the two EXX of an access would work on the wrong register bank");
        }
        for (auto* h : g->callees) if (h->defined) work.push_back(h);
      }
    }
  }
  if (!hasSetup && !opt.bare) out += needInit ? (opt.optLevel >= 3 ? "SETUP:\n  JP @ZZ_INIT\n\n" : "SETUP:\n  CALL @ZZ_INIT\n  RET\n\n") : "SETUP:\n  RET\n\n";   // INIT.z80 does CALL SETUP / queues MAIN
  if (!hasMain && !opt.bare) out += "MAIN:\n  RET\n\n";

  // runtime routines (with their dependencies). A function at the small level calls the compact routine, but when the
  // fast one of the same name is linked anyway (some other function needs it) calling that costs no bytes and is faster
  {
    std::set<std::string> fastSet;
    std::vector<std::string> w;
    for (auto& n : rt) if (n.compare(0, 5, "@ZZC_") != 0) w.push_back(n);
    while (!w.empty()) {
      std::string n = w.back(); w.pop_back();
      if (!fastSet.insert(n).second) continue;
      if (auto* r = Runtime::find(n)) for (auto& d : r->needs) w.push_back(d);
    }
    for (auto it = rt.begin(); it != rt.end();) {
      std::string u = "@ZZ_" + it->substr(std::min<size_t>(5, it->size()));
      if (it->compare(0, 5, "@ZZC_") == 0 && fastSet.count(u)) {
        const std::string from = "CALL " + *it + "\n", to = "CALL " + u + "\n";
        for (size_t p = 0; (p = out.find(from, p)) != std::string::npos; p += to.size()) out.replace(p, from.size(), to);
        it = rt.erase(it);
      } else ++it;
    }
  }
  // runtime routines (with their dependencies)
  std::set<std::string> done;
  std::vector<std::string> todo(rt.begin(), rt.end());
  while (!todo.empty()) {
    std::string n = todo.back(); todo.pop_back();
    if (!done.insert(n).second) continue;
    const Runtime::Routine* r = Runtime::find(n);
    if (!r) continue;
    for (auto& d : r->needs) todo.push_back(d);
  }
  for (auto& n : done) if (auto* r = Runtime::find(n)) out += r->text + "\n";

  // data (computes sizes needed by the init routine first)
  std::string codeText;
  codeText.swap(out);
  emitGlobals();
  std::string dataText;
  dataText.swap(out);
  emitStrings();
  std::string strText;
  strText.swap(out);
  if (needInit) emitInitRoutine();
  std::string initText;
  initText.swap(out);

  out = saved;
  out += ";; Generated by zazy";
  if (!opt.source.empty()) out += " from " + opt.source;
  out += "\n;; Do not edit, change the C source instead\n\n";

  // `#pragma define NAME` lines (`DEFINE NAME`) go on top, in source order, before any INCLUDE; the INCLUDEs follow
  // (`#pragma asm` lines such as `NAME EQU ...` stay where they are: they use constants of the files above them)
  auto isDefine = [](const std::string& a) { return a.compare(0, 8, "\x01" "DEFINE ") == 0; };
  auto putIncludes = [&]() { for (auto& a : asmIncludes) if (!isDefine(a)) out += asmLine(a); };
  { bool any = false; for (auto& a : asmIncludes) if (isDefine(a)) { out += asmLine(a); any = true; } if (any) out += "\n"; }

  if (opt.bare) {
    out += ";; --bare: no Init.z80, a minimal reset code\nORG 0x0000\n  LD SP, 0x5FFF\n  JP @ZZ_START\n\n"
           "ORG 0x0010\nRST10:       ;; aka SHOW CHAR\n  OUT (0x00), A\n  RET\n\n"
           "ORG 0x0018\nRST18:       ;; aka SHOW STRING\n  LD A, (HL)\n  OR A\n  RET Z\n  OUT (0x00), A\n  INC HL\n  JR RST18-$\n\n"
           "ORG 0x0020\nRST20:       ;; aka LOAD WORD\n  LD A, (HL)\n  INC HL\n  LD H, (HL)\n  LD L, A\n  RET\n\n"
           "ORG 0x0100\n@ZZ_START:\n";
    if (useHeap && needMem) out += "  CALL @MINIT\n";                                   // the heap has to exist before @ZZ_INIT asks it for the globals
    if (hasSetup) out += "  CALL SETUP\n"; else if (needInit) out += "  CALL @ZZ_INIT\n";
    if (hasMain) out += "  CALL MAIN\n";
    out += "  HALT\n\n";
  } else {
    out += "INCLUDE \"" + opt.initPath + "\"\n";
    putIncludes();
    out += "\n";
  }
  if (opt.bare && useHeap) putIncludes();          // the EQUs of the globals use MEMORY_SRAM_ADDR of the heap library: it must come first
  out += ";; Variables\n" + equText + "\n";
  auto baseName = [](const std::string& p) { size_t k = p.find_last_of("/\\"); return k == std::string::npos ? p : p.substr(k + 1); };
  out += codeText;
  if (opt.bare && !useHeap) putIncludes();
  {
    bool usesMath = false;
    for (const char* r : {"CALL @MUL16x8", "CALL @DIV8", "CALL @DIV16x8"}) if (codeText.find(r) != std::string::npos) usesMath = true;
    bool have = false;
    for (auto& a : asmIncludes) if (baseName(a) == "Math.z80" || baseName(a) == baseName(opt.mathPath)) have = true;
    if (usesMath && !have) out += "\n;; hand written multiplication / division used by the code above\nINCLUDE \"" + opt.mathPath + "\"\n";
  }
  {
    // lib/MATH.z80 assembles only what is asked for: DEFINE every routine the program names, then INCLUDE the library
    static const std::regex name("@((?:F24|F16|MATH)_[A-Z0-9_]+)");
    std::set<std::string> want;
    for (auto it = std::sregex_iterator(codeText.begin(), codeText.end(), name); it != std::sregex_iterator(); ++it) want.insert((*it)[1]);
    bool have = false;
    for (auto& a : asmIncludes) if (baseName(a) == baseName(opt.floatPath)) have = true;
    if (!want.empty() && !have) {
      out += "\n;; floating point / integer routines (lib/MATH.z80): only the ones listed here are assembled\n";
      for (auto& n : want) out += "DEFINE " + n + "\n";
      out += "INCLUDE \"" + opt.floatPath + "\"\n";
    }
  }
  out += initText;
  out += dataText;
  out += "\n;; String literals\n" + strText;
  if (opt.map) *opt.map = mapReport(live, done, asmIncludes);
  return out;
}

};
