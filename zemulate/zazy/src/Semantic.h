#pragma once
#include <map>
#include <set>
#include "Symbols.h"
#include "Parser/Walk.h"
#include "Utils/Float.h"
#include "Utils/Report.h"

namespace Zazy {

/**
 * Semantic analysis: resolves names, types every expression, folds constants, inserts the
 * implicit conversions as explicit Cast nodes, lays out stack frames and collects switch cases
 * and string literals. After it ran without errors the tree is ready for the code generator,
 * which never has to think about types again.
 *
 * Arithmetic width rule (differs from ISO C on purpose, it keeps 8 bit code 8 bit):
 *   an operation is done in the wider of its operand types, constants adopt the other operand's
 *   type when they fit. When such a narrow result is *assigned / passed / cast to a wider type*
 *   the whole expression is redone in the wider type (retype), so `uint16_t c = a + b` with two
 *   uint8_t does not lose the carry. Comparisons, division and right shifts are never retyped.
 */
class Semantic {
public:
  std::deque<Symbol> symStore;
  std::deque<FuncInfo> fnStore;
  std::vector<FuncInfo*> funcs;          // in source order
  std::vector<Symbol*> globals;          // variables incl. static locals, in source order
  std::vector<std::string> strings;      // string literal pool
  int optLevel = 0;                      // -O level: 2 and up walk loops with pointers (see walkLoop)

  bool run(std::vector<stmt_t>& prog) {
    int before = Diag::errorCount();
    scopes.clear();
    scopes.emplace_back();
    declareBuiltins();

    staticInfo(prog);
    // pass 1: names of all functions and globals (so order of definition does not matter)
    for (auto& s : prog) {
      try {
        if (auto* f = dynamic_cast<Decl::Func*>(s.get())) { curFile = fileOf(f->tok); declareFunc(f); }
        else if (auto* v = dynamic_cast<Decl::Var*>(s.get())) { curFile = fileOf(v->tok); declareGlobal(v); }
      } catch (Abort&) {}
    }
    promoInfo(prog);
    // pass 2: initialisers and bodies
    for (auto& s : prog) {
      try {
        if (auto* f = dynamic_cast<Decl::Func*>(s.get())) { curFile = fileOf(f->tok); if (f->body && f->info) checkFunc(f); }       // no info: declareFunc refused it (redefinition ...)
        else if (auto* v = dynamic_cast<Decl::Var*>(s.get())) { curFile = fileOf(v->tok); if (v->init) checkGlobalInit(v); }
      } catch (Abort&) {}
    }
    curFile.clear();
    for (auto* f : funcs) {
      if (f->used && !f->defined && !f->decl->bind.bound)
        Diag::error(f->decl->tok ? f->decl->tok->line : 0, f->decl->tok ? f->decl->tok->col : 0, "function '" + f->name + "' is used but never defined");
    }
    return Diag::errorCount() == before;
  }

  int strLabel(const std::string& bytes) {
    for (size_t i = 0; i < strings.size(); i++) if (strings[i] == bytes) return (int)i;
    strings.push_back(bytes);
    return (int)strings.size() - 1;
  }

  Symbol* findGlobal(const std::string& n) {
    auto st = scopes[0].find(staticKey(n));                 // a static of the file that is being read hides the program wide name
    if (st != scopes[0].end()) return st->second;
    auto it = scopes[0].find(n);
    return it == scopes[0].end() ? nullptr : it->second;
  }

  // ------------------------------------------------------------------ type helpers (public: used by CodeGen)
  static bool fits(int32_t v, const Type* t) {
    switch (t->kind) {
      case Type::U8:  return v >= 0 && v <= 255;
      case Type::I8:  return v >= -128 && v <= 127;
      case Type::U16: case Type::PTR: return v >= 0 && v <= 65535;
      case Type::I16: return v >= -32768 && v <= 32767;
      default: return false;
    }
  }

  static Type* valueType(int32_t v) {
    if (v >= 0 && v <= 255) return Types::U8();
    if (v >= -128 && v < 0) return Types::I8();
    if (v >= 256 && v <= 65535) return Types::U16();
    return Types::I16();
  }

  static int32_t truncTo(int32_t v, const Type* t) {
    switch (t->kind) {
      case Type::U8:  return v & 0xFF;
      case Type::I8:  return (int8_t)v;
      case Type::U16: case Type::PTR: return v & 0xFFFF;
      case Type::I16: return (int16_t)v;
      default: return v;
    }
  }

private:
  struct Abort {};

  std::vector<std::map<std::string, Symbol*>> scopes;
  FuncInfo* fn = nullptr;
  int curOff = 0;
  int loopDepth = 0, switchDepth = 0;
  std::vector<Stmt::Switch*> switches;
  std::set<std::string> gotoTargets;
  std::vector<std::pair<std::string, token_t>> gotos;
  int staticSeq = 0;
  std::set<std::string> usedLabels;

  // ------------------------------------------------------------------ diagnostics
  [[noreturn]] void fail(const token_t& t, const std::string& msg) {
    Diag::error(t ? t->line : 0, t ? t->col : 0, msg);
    throw Abort();
  }
  void err(const token_t& t, const std::string& msg) { Diag::error(t ? t->line : 0, t ? t->col : 0, msg); }
  void warn(const token_t& t, const std::string& msg) { Diag::warning(t ? t->line : 0, t ? t->col : 0, msg); }

  // ------------------------------------------------------------------ scopes
  Symbol* newSym(Symbol::Kind k, const std::string& n, Type* t) {
    symStore.emplace_back();
    Symbol* s = &symStore.back();
    s->kind = k; s->name = n; s->type = t;
    return s;
  }

  Symbol* lookup(const std::string& n) {
    for (size_t i = scopes.size(); i-- > 1;) {
      auto it = scopes[i].find(n);
      if (it != scopes[i].end()) return it->second;
    }
    return findGlobal(n);
  }

  // ------------------------------------------------------------------ `static` at file scope: private to the file that declares it
  //   A static function or global is stored in the global scope under "name\x01file", so the file that declares it finds it first, any other
  //   file does not find it at all and can declare a static of the same name itself. The labels stay `@name` / `_name` unless another symbol of the
  //   program has that name: then each static gets a suffix `_s<n>` of its file.
  std::string curFile;                                       // the file of the declaration (or body) that is being analysed
  std::map<std::string, int> fileIdx;                        // file -> n of its `_s<n>` suffix
  std::map<std::string, std::set<std::string>> staticFiles;  // name -> the files that declare a file private static of that name
  std::set<std::string> staticClash;                         // the names that more than one symbol of the program has, one of them a static
  std::string fileOf(const token_t& t) {
    const auto& o = Diag::origins();
    const int line = t ? t->line : 0;
    return line >= 1 && line <= (int)o.size() ? o[line - 1].file : std::string();
  }
  // where a token came from, for the optimisation report: file:line of the real source
  std::string atTok(const token_t& t) { return t ? Diag::at(t->line) : std::string(); }
  bool repQuiet = false;                                       // the promoted loop is looked at a second time (it sits in its new block): the report heard about it already
  const Statement* promoLoop = nullptr;
  // one decision of the optimiser, for --opt-report (nothing happens unless the report was asked for)
  void rep(const char* cat, const char* status, const std::string& subject, const std::string& reason, const token_t& t, int spec = -1) {
    if (!Report::on() || !fn || repQuiet) return;
    Report::Event e;
    e.cat = cat; e.status = status; e.subject = subject; e.reason = reason; e.at = atTok(t); e.spec = spec;
    Report::event(fn->label, e);
  }
  std::string staticKey(const std::string& n) const { return n + "\x01" + curFile; }
  std::string fileTag(const std::string& file) {
    auto it = fileIdx.find(file);
    if (it == fileIdx.end()) it = fileIdx.emplace(file, (int)fileIdx.size() + 1).first;
    return "_s" + std::to_string(it->second);
  }
  void staticInfo(std::vector<stmt_t>& prog) {
    fileIdx.clear(); staticFiles.clear(); staticClash.clear();
    std::map<std::string, std::set<std::pair<std::string, bool>>> decls;      // name -> (file, static?) of every file scope declaration
    auto note = [&](const std::string& name, const token_t& tok, bool st, bool local) {
      if (local) return;
      const std::string f = fileOf(tok);
      decls[name].insert({st ? f : std::string(), st});
      if (st) staticFiles[name].insert(f);
    };
    for (auto& s : prog) {
      if (auto* f = dynamic_cast<Decl::Func*>(s.get())) note(f->name, f->tok, f->isStatic, false);
      else if (auto* v = dynamic_cast<Decl::Var*>(s.get())) note(v->name, v->tok, v->isStatic, false);
    }
    for (auto& d : decls) if (d.second.size() > 1) for (auto& e : d.second) if (e.second) { staticClash.insert(d.first); break; }
  }
  // the message for a name that is not visible: a static of another file gets said so
  std::string notVisible(const std::string& name, const std::string& what) {
    auto it = staticFiles.find(name);
    if (it != staticFiles.end()) {
      for (auto& f : it->second) if (f != curFile) return "'" + name + "' is static in " + f + " and can only be used there";
    }
    return what;
  }

  static std::string mangle(std::string s) {
    // the assembler's reader treats these upper case words as directives anywhere inside a line
    for (const char* bad : {"INCLUDE", "MACRO", "ENDM"}) {
      size_t p;
      while ((p = s.find(bad)) != std::string::npos) s.insert(p + 1, "_");
    }
    return s;
  }

  // ------------------------------------------------------------------ builtins used by lowered initializers
  std::vector<std::shared_ptr<Decl::Func>> builtins;

  void builtin(const std::string& name, std::vector<Type*> ps, const std::string& label, std::vector<std::string> in) {
    auto f = std::make_shared<Decl::Func>();
    f->name = name; f->ret = Types::Void(); f->isExtern = true;
    for (size_t i = 0; i < ps.size(); i++) { Decl::Param p; p.name = "a" + std::to_string(i); p.type = ps[i]; f->params.push_back(p); }
    f->type = Types::func(f->ret, ps);
    f->bind.bound = true; f->bind.label = label; f->bind.in = in; f->bind.hasClobber = false;
    builtins.push_back(f);
    declareFunc(f.get());
  }

  void declareBuiltins() {
    Type* bp = Types::ptr(Types::U8());
    builtin("zz_memset", {bp, Types::U8(), Types::U16()}, "@ZZ_MEMSET", {"HL", "A", "BC"});
    builtin("zz_memcpy", {bp, Types::ptr(Types::constOf(Types::U8()), true), Types::U16()}, "$ldir", {"DE", "HL", "BC"});
  }

  // ------------------------------------------------------------------ lowering of local initializers
  expr_t numLit(int32_t v, const token_t& tok) {
    auto l = std::make_shared<Expr::Literal>(Expr::Literal::NUM, v);
    l->tok = tok;
    return l;
  }

  expr_t byteAddr(expr_t lvalue, const token_t& tok) {
    auto a = std::make_shared<Expr::Unary>(AMPERSAND, lvalue);
    a->tok = tok;
    auto c = std::make_shared<Expr::Cast>(Types::ptr(Types::U8()), a);
    c->tok = tok;
    return c;
  }

  void callStmt(const std::string& fname, std::vector<expr_t> args, const token_t& tok, std::vector<stmt_t>& out) {
    auto v = std::make_shared<Expr::Var>(fname);
    v->tok = tok;
    auto call = std::make_shared<Expr::Invoke>(v, std::move(args));
    call->tok = tok;
    auto es = std::make_shared<Stmt::ExprStmt>(call);
    es->tok = tok;
    out.push_back(es);
  }

  void zeroBytes(expr_t lvalue, uint32_t count, const token_t& tok, std::vector<stmt_t>& out) {
    if (!count) return;
    callStmt("zz_memset", {byteAddr(lvalue, tok), numLit(0, tok), numLit((int32_t)count, tok)}, tok, out);
  }

  void lower(expr_t target, Type* t, expr_t init, std::vector<stmt_t>& out, const token_t& tok) {
    if (auto* lst = dynamic_cast<Expr::Array*>(init.get())) {
      if (t->isArray()) {
        size_t i = 0;
        for (; i < lst->elems.size(); i++) {
          auto ix = std::make_shared<Expr::Index>(target, numLit((int32_t)i, tok));
          ix->tok = tok;
          if (lst->elems[i]) { lower(ix, t->base, lst->elems[i], out, tok); continue; }
          size_t run = 1;                                  // a gap left by designators: one memset for all of it
          while (i + run < lst->elems.size() && !lst->elems[i + run]) run++;
          zeroBytes(ix, (uint32_t)run * t->base->size(), tok, out);
          i += run - 1;
        }
        if (i < t->count) {
          auto ix = std::make_shared<Expr::Index>(target, numLit((int32_t)i, tok));
          ix->tok = tok;
          zeroBytes(ix, (t->count - (uint32_t)i) * t->base->size(), tok, out);
        }
      } else if (t->isStruct() && t->sdef->isUnion) {
        auto& m = t->sdef->members[lst->member];
        if (lst->elems.empty() || m.bitWidth || m.type->size() < t->size()) zeroBytes(target, t->size(), tok, out);
        if (!lst->elems.empty()) {
          auto f = std::make_shared<Expr::Field>(target, m.name, false);
          f->tok = tok;
          lower(f, m.type, lst->elems[0], out, tok);
        }
      } else if (t->isStruct()) {
        auto& ms = t->sdef->members;
        if (t->sdef->hasBits) zeroBytes(target, t->size(), tok, out);    // bit-fields share bytes: clear them all first, then store the given ones
        for (size_t i = 0; i < ms.size(); i++) {
          auto f = std::make_shared<Expr::Field>(target, ms[i].name, false);
          f->tok = tok;
          if (i < lst->elems.size() && lst->elems[i]) lower(f, ms[i].type, lst->elems[i], out, tok);
          else if (!t->sdef->hasBits) zeroBytes(f, ms[i].type->size(), tok, out);
        }
      } else lower(target, t, lst->elems[0], out, tok);
      return;
    }
    if (t->isArray()) {                                   // char s[N] = "text"
      auto* lit = dynamic_cast<Expr::Literal*>(init.get());
      lit->label = strLabel(lit->bytes);
      lit->ty = Types::array(Types::constOf(Types::U8()), (uint32_t)lit->bytes.size() + 1);
      uint32_t n = std::min<uint32_t>((uint32_t)lit->bytes.size() + 1, t->count);
      auto ix = std::make_shared<Expr::Index>(target, numLit(0, tok));
      ix->tok = tok;
      callStmt("zz_memcpy", {byteAddr(ix, tok), init, numLit((int32_t)n, tok)}, tok, out);
      if (n < t->count) {
        auto ix2 = std::make_shared<Expr::Index>(target, numLit((int32_t)n, tok));
        ix2->tok = tok;
        zeroBytes(ix2, t->count - n, tok, out);
      }
      return;
    }
    auto a = std::make_shared<Expr::Assign>(ASSIGN, target, init);
    a->tok = tok;
    a->isInit = true;
    auto es = std::make_shared<Stmt::ExprStmt>(a);
    es->tok = tok;
    out.push_back(es);
  }

  // ------------------------------------------------------------------ declarations
  static bool regIs8(const std::string& r) { return r.size() == 1; }

  // ------------------------------------------------------------------ inline
  // `inline` works for a function whose body is a single `return expr;` (a void one: a single expression statement, or nothing).
  // The expression is copied here, before the pass over the bodies changes the tree; tryInline puts a copy at every call.
  // Anything else stays an ordinary (static) function, `inline` is only a hint.
  int inlineDepth = 0;

  void prepareInline(Decl::Func* d, FuncInfo* fi) {
    if (d->isNaked || d->isInterrupt || d->bind.bound) return;
    auto* b = dynamic_cast<Stmt::Block*>(d->body.get());
    if (!b || b->body.size() > 1) return;
    const bool isVoid = d->ret->isVoid();
    expr_t e;
    if (b->body.empty()) {
      if (!isVoid) return;
      e = std::make_shared<Expr::Literal>(Expr::Literal::NUM, 0);
    } else if (auto* r = dynamic_cast<Stmt::Return*>(b->body[0].get())) {
      if (isVoid || !r->value) return;
      e = r->value;
    } else if (auto* es = dynamic_cast<Stmt::ExprStmt*>(b->body[0].get())) {
      if (!isVoid) return;
      e = es->e;
    } else return;
    if (Clone::calls(e, d->name)) return;
    std::vector<std::string> names;
    for (auto& p : d->params) {
      int n = 0; bool cond = false, bad = false;
      Clone::uses(e, p.name, n, cond, bad);
      if (bad) return;                                    // the parameter is assigned or its address is taken: it needs a variable of its own
      names.push_back(p.name);
    }
    fi->inlineBody = Clone::expr(e, nullptr, false);
    fi->inlineParams = names;
    fi->inlineVoid = isVoid;
  }

  // -O3: a leaf whose body is one small expression is expanded at the calls (no CALL / RET, no argument shuffling; a constant argument folds into
  // the expression). It stays a function of its own: an address taken, a call from asm, a call at a lower level still find it.
  std::string autoStatus, autoMsg, autoAt;                      // what autoInline decided, written to the report once the label is known
  void autoInline(Decl::Func* d, FuncInfo* fi) {
    prepareInline(d, fi);
    if (!fi->inlineBody) return;
    int nodes = 0; bool call = false;
    Walk::expr(fi->inlineBody, [&](Expression* x) {
      if (dynamic_cast<Expr::Invoke*>(x)) call = true;
      if (!dynamic_cast<Expr::Group*>(x)) nodes++;
    });
    if (Report::on() && d->name != "main" && d->name != "setup") {
      autoStatus = (call || nodes > 10 || fi->inlineVoid) ? "REJECTED" : "APPLIED"; autoAt = atTok(d->tok);
      autoMsg = call ? "the body calls another function" : nodes > 10 ? "the body has " + std::to_string(nodes) + " nodes, the limit is 10" : fi->inlineVoid ? "a void function is not expanded automatically"
                : "a leaf with a one expression body of " + std::to_string(nodes) + " nodes: calls are expanded at -O3 (it stays a function for addresses and asm)";
    }
    if (call || nodes > 10 || fi->inlineVoid) { fi->inlineBody = nullptr; fi->inlineParams.clear(); return; }
    fi->inlineAuto = true;
  }

  bool tryInline(expr_t& e, Expr::Invoke* c) {
    Expression* ce = c->callee.get();
    while (auto* g = dynamic_cast<Expr::Group*>(ce)) ce = g->e.get();
    auto* v = dynamic_cast<Expr::Var*>(ce);
    if (!v) return false;
    Symbol* s = v->globalOnly ? findGlobal(v->name) : lookup(v->name);
    if (!s || s->kind != Symbol::FUNC) return false;
    FuncInfo* f = s->fn;
    if (!f->inlineBody) return false;
    const std::string callSub = "call to " + f->name;
    if (inlineDepth >= 6 || c->args.size() != f->inlineParams.size()) { rep("inline", "SKIPPED", callSub, inlineDepth >= 6 ? "expansions nested 6 deep" : "wrong number of arguments", c->tok); return false; }
    if (f->inlineAuto && (fn && fn->decl && fn->decl->optLevel >= 0 ? fn->decl->optLevel : optLevel) < 3) { rep("inline", "SKIPPED", callSub, "automatic expansion needs -O3 (mark the function `inline` to expand it at every level)", c->tok); return false; }
    if (f->file != curFile) {                                    // the body is read in the caller's file: a name it takes from a file private static of its own file would not be found there
      bool priv = false;
      Walk::expr(f->inlineBody, [&](Expression* x) { if (auto* bv = dynamic_cast<Expr::Var*>(x)) { auto it = staticFiles.find(bv->name); if (it != staticFiles.end() && it->second.count(f->file)) priv = true; } });
      if (priv) { rep("inline", "SKIPPED", callSub, "its body names a file private static of " + f->file + ", which this file cannot see", c->tok); return false; }
    }
    // an argument that does something (a call, ++) has to be evaluated exactly once and always: it is only replaced when its parameter is
    // used once, outside of && || ?: .  A harmless argument (a constant, a variable ...) may be copied to every use.
    for (size_t i = 0; i < c->args.size(); i++) {
      int n = 0; bool cond = false, bad = false;
      Clone::uses(f->inlineBody, f->inlineParams[i], n, cond, bad);
      bool effects = Clone::hasEffects(c->args[i]);
      if (!effects) if (auto* av = dynamic_cast<Expr::Var*>(c->args[i].get())) { Symbol* as = lookup(av->name); if (as && Types::isVolatileObj(as->type) && n != 1) effects = true; }
      if (effects && (n != 1 || cond)) { rep("inline", "SKIPPED", callSub, "argument " + std::to_string(i + 1) + " has side effects (a call, ++, volatile) and the parameter is used " + (cond ? "conditionally" : std::to_string(n) + " times") + ": it must be evaluated exactly once", c->tok); return false; }
    }
    // a constant argument is folded at its parameter's width, so `x << 4` of the byte 255 would lose its upper bits where the function (a variable x, the result
    // widened to the return type) keeps them: a constant for a parameter narrower than the result is left to the call
    // (a body that is just the parameter, `return v;`, does no arithmetic that could lose bits: the widening helper `uint16_t widen(uint8_t v)` still inlines)
    auto bare = [&](size_t i) { auto* bv = dynamic_cast<Expr::Var*>(Walk::strip(f->inlineBody.get())); return bv && bv->name == f->inlineParams[i]; };
    for (size_t i = 0; i < c->args.size(); i++) {
      bool var = false;
      Walk::expr(c->args[i], [&](Expression* x) { if (dynamic_cast<Expr::Var*>(x) || dynamic_cast<Expr::Invoke*>(x) || dynamic_cast<Expr::Index*>(x) || dynamic_cast<Expr::Field*>(x) || dynamic_cast<Expr::Assign*>(x)) var = true; });
      Type* pt = f->type->params[i];
      if (!var && !bare(i) && f->ret->isScalar() && pt->isScalar() && pt->width() < f->ret->width()) { rep("inline", "SKIPPED", callSub, "a constant argument folded at the parameter's narrower width could lose bits the function keeps", c->tok); return false; }
    }
    std::map<std::string, size_t> idx;
    for (size_t i = 0; i < f->inlineParams.size(); i++) idx[f->inlineParams[i]] = i;
    auto args = c->args;
    Clone::Subst sub = [&](const std::string& name) -> expr_t {
      auto it = idx.find(name);
      if (it == idx.end()) return nullptr;
      expr_t a = Clone::expr(args[it->second], nullptr, false);
      auto g = std::make_shared<Expr::Group>(a); g->tok = args[it->second]->tok;
      auto cs = std::make_shared<Expr::Cast>(f->type->params[it->second], g); cs->tok = args[it->second]->tok;
      auto g2 = std::make_shared<Expr::Group>(cs); g2->tok = cs->tok;
      return g2;
    };
    expr_t body = Clone::expr(f->inlineBody, sub, true);
    auto grp = std::make_shared<Expr::Group>(body); grp->tok = c->tok;
    rep("inline", "APPLIED", callSub, std::string(f->inlineAuto ? "automatic expansion (-O3)" : "declared inline") + ": no CALL / RET, no argument shuffling; the exact saving is not measured at this point", c->tok);
    inlineDepth++;
    try {
      if (f->ret->isVoid()) { auto res = std::make_shared<Expr::Cast>(f->ret, grp); res->tok = c->tok; e = res; expr(e); }
      else { e = grp; coerce(e, f->ret, c->tok, "return"); }                  // the same conversion as `return expr;` in the function: `uint16_t f(uint8_t x) { return x << 4; }` widens the shift
    } catch (...) { inlineDepth--; throw; }
    inlineDepth--;
    return true;
  }

  // the symbol that a file scope declaration of `name` continues: a static one of this file, or the program wide one (never the other kind)
  Symbol* sameLinkage(const std::string& name, bool st, const token_t& tok) {
    auto s = scopes[0].find(staticKey(name)), g = scopes[0].find(name);
    if (st) {
      if (s != scopes[0].end()) return s->second;
      if (g != scopes[0].end() && g->second->file == curFile) fail(tok, "static declaration of '" + name + "' follows a non-static one");   // (the same file: another file's global of that name is a different object)
      return nullptr;
    }
    if (s != scopes[0].end()) return s->second;                 // like C: a declaration without `static` after a static one keeps the file private linkage
    return g == scopes[0].end() ? nullptr : g->second;
  }

  void declareFunc(Decl::Func* d) {
    Symbol* ex = sameLinkage(d->name, d->isStatic, d->tok);
    if (ex && ex->fileStatic) d->isStatic = true;
    FuncInfo* fi = nullptr;
    if (ex) {
      if (ex->kind != Symbol::FUNC) fail(d->tok, "'" + d->name + "' redeclared as a function");
      fi = ex->fn;
      if (!Types::same(fi->type, d->type)) fail(d->tok, "conflicting types for '" + d->name + "': " + Types::str(fi->type) + " vs " + Types::str(d->type));
      if (d->body && fi->defined) fail(d->tok, "redefinition of '" + d->name + "'");
      if (d->bind.bound && fi->decl->bind.bound && d->bind.label != fi->decl->bind.label) fail(d->tok, "conflicting asm binding for '" + d->name + "'");
    } else {
      fnStore.emplace_back();
      fi = &fnStore.back();
      Symbol* s = newSym(Symbol::FUNC, d->name, d->type);
      s->fn = fi; s->isExtern = d->isExtern;
      fi->sym = s;
      fi->name = d->name; fi->type = d->type; fi->ret = d->ret;
      fi->file = curFile;
      s->fileStatic = d->isStatic; s->file = curFile;
      if (d->isStatic && staticClash.count(d->name)) fi->tag = fileTag(curFile);
      scopes[0][d->isStatic ? staticKey(d->name) : d->name] = s;
      funcs.push_back(fi);
    }
    if (!fi->decl || d->body || (d->bind.bound && !fi->decl->bind.bound)) fi->decl = d;
    d->info = fi;
    if (d->isInline && d->body && !fi->inlineBody) prepareInline(d, fi);
    else if (optLevel >= 3 && d->optLevel < 0 && d->body && !fi->inlineBody && !d->isUsedMark && !d->isStatic) autoInline(d, fi);
    fi->isStatic = d->isStatic || d->isInline || (fi->inlineBody && !fi->inlineAuto);      // like C99 `inline`: no stand-alone copy unless something needs one
    fi->isNaked = d->isNaked;
    fi->isInterrupt = d->isInterrupt;
    if (d->isUsedMark) fi->isUsedMark = true;
    if (d->body) fi->defined = true;

    if (d->bind.bound) {
      fi->label = d->bind.label;
      checkBinding(d);
    } else {
      fi->label = d->name == "main" ? "MAIN" : d->name == "setup" ? "SETUP" : "@" + mangle(d->name) + fi->tag;
      if (d->type->params.size() > 3) fail(d->tok, "'" + d->name + "' has " + std::to_string(d->type->params.size()) + " parameters, at most 3 are passed in registers (pass a struct pointer instead)");
    }
    if (!autoStatus.empty()) {
      Report::Event e; e.cat = "inline"; e.status = autoStatus; e.subject = d->name + " (automatic expansion)"; e.reason = autoMsg; e.at = autoAt;
      Report::event(fi->label, e);
      autoStatus.clear();
    }
    checkFloatSlots(d->type->params, d->tok);
    if (d->name == "main" || d->name == "setup") {
      if (!d->type->params.empty()) err(d->tok, "'" + d->name + "' must not take parameters");
      if (!d->ret->isVoid()) warn(d->tok, "'" + d->name + "' should return void");
    }
    if (d->isNaked && !d->params.empty()) err(d->tok, "naked function '" + d->name + "' cannot have parameters");
    if (d->isInterrupt) {
      if (!d->params.empty()) err(d->tok, "interrupt function '" + d->name + "' cannot have parameters");
      if (!d->ret->isVoid()) err(d->tok, "interrupt function '" + d->name + "' must return void");
      if (d->isNaked) err(d->tok, "'" + d->name + "' cannot be both naked and interrupt");
    }
    if (d->body && d->bind.bound) fi->used = true;                // named entry points are referenced from asm
  }

  /** a function is referenced: remember who by (for dead function removal) */
  void noteRef(FuncInfo* f) {
    f->used = true;
    if (fn) fn->callees.insert(f); else f->rootRef = true;
  }

  void checkBinding(Decl::Func* d) {
    auto& b = d->bind;
    if (!b.in.empty()) {
      if (b.in.size() != d->params.size()) fail(d->tok, "in(...) lists " + std::to_string(b.in.size()) + " registers for " + std::to_string(d->params.size()) + " parameters");
      std::set<std::string> seen;
      for (size_t i = 0; i < b.in.size(); i++) {
        if (d->params[i].type->kind == Type::F24) fail(d->tok, "a float_24t parameter always travels in A:HL / C:DE, it cannot be listed in in(...)");
        bool w8 = d->params[i].type->width() == 1;
        if (w8 != regIs8(b.in[i])) fail(d->tok, "parameter " + std::to_string(i + 1) + " of '" + d->name + "' is " + std::string(w8 ? "8" : "16") + " bit, register " + b.in[i] + " is not");
        if (!seen.insert(b.in[i]).second) fail(d->tok, "register " + b.in[i] + " used twice in in(...)");
      }
    } else if (d->params.size() > 3) fail(d->tok, "too many parameters, give an explicit in(...) list");
    if (!b.out.empty()) {
      if (d->ret->isVoid()) fail(d->tok, "out(" + b.out + ") on a void function");
      if (d->ret->kind == Type::F24) fail(d->tok, "a float_24t result always comes back in A:HL, it cannot be listed in out(...)");
      bool w8 = d->ret->width() == 1;
      if (w8 != regIs8(b.out)) fail(d->tok, "return value of '" + d->name + "' does not fit register " + b.out);
    }
  }

  // `#pragma reg IY|IYH|IYL|BC'|DE'|HL'|B'..L'`: what a variable in a register may be
  std::map<std::string, std::string> regOwner;           // register -> variable that holds it
  void checkRegVar(Decl::Var* v, Symbol* ex) {
    const std::string& r = v->reg;
    if (ex) fail(v->tok, "'" + v->name + "' is declared twice, a variable in register " + r + " is declared once");
    if (v->hasAddr) fail(v->tok, "'" + v->name + "': __at and #pragma reg exclude each other");
    if (v->isConst) fail(v->tok, "'" + v->name + "': a const variable cannot live in a register (it would not be read only), drop the const or the pragma");
    if (!v->type->isScalar()) fail(v->tok, "'" + v->name + "' does not fit into register " + r);
    if (v->type->kind == Type::F24) fail(v->tok, "'" + v->name + "' is a float_24t (3 bytes), it does not fit into register " + r);
    auto pairOf = [](const std::string& x) -> std::string {            // the 16 bit register a name belongs to
      if (x == "IY" || x == "IYH" || x == "IYL") return "IY";
      return x.size() == 3 ? x : std::string(x[0] == 'B' || x[0] == 'C' ? "BC'" : x[0] == 'D' || x[0] == 'E' ? "DE'" : "HL'");
    };
    const bool is16 = r == "IY" || (r.size() == 3 && r.back() == '\'');
    const std::string pr = pairOf(r);
    const std::string halves = pr == "IY" ? "IYH or IYL" : std::string(1, pr[0]) + "' or " + pr[1] + "'";
    int w = (int)v->type->width();
    if (is16 && w != 2) fail(v->tok, "'" + v->name + "' is " + std::to_string(w * 8) + " bit, register " + r + " holds 16 bits: use " + halves + " for an 8 bit variable");
    if (!is16 && w != 1) fail(v->tok, "'" + v->name + "' is " + std::to_string(w * 8) + " bit, register " + r + " holds 8 bits: use " + pr + " for a 16 bit variable");
    for (auto& o : regOwner) {
      if (pairOf(o.first) != pr) continue;
      const bool o16 = o.first == pr;
      if (o.first == r || is16 || o16)                                 // the same register, or the pair and one of its halves
        fail(v->tok, "register " + r + " is already used by '" + o.second + "' (" + o.first + ")" + (o.first == r ? "" : ", " + pr + " is " + (pr == "IY" ? "IYH:IYL" : std::string(1, pr[0]) + "':" + pr[1] + "'")));
    }
    regOwner[r] = v->name;
  }

  void declareGlobal(Decl::Var* v) {
    Symbol* ex = sameLinkage(v->name, v->isStatic, v->tok);
    if (ex && ex->fileStatic) v->isStatic = true;
    if (!v->reg.empty()) checkRegVar(v, ex);
    if (ex) {
      if (ex->kind == Symbol::FUNC) fail(v->tok, "'" + v->name + "' redeclared as a variable");
      if (!ex->reg.empty() && v->reg.empty()) fail(v->tok, "'" + v->name + "' lives in register " + ex->reg + ", declare it only once");
      if (!Types::same(ex->type, v->type) && !(ex->type->isArray() && v->type->isArray() && Types::same(ex->type->base, v->type->base)))
        fail(v->tok, "conflicting types for '" + v->name + "'");
      if (!v->isExtern && !ex->isExtern && !(ex->var && !ex->var->init && !v->init)) {
        if (v->init && ex->var && ex->var->init) fail(v->tok, "redefinition of '" + v->name + "'");
      }
      if (!v->isExtern) { ex->isExtern = false; if (v->init || !ex->var) ex->var = v; ex->type = v->type; }
      v->sym = ex;
      return;
    }
    Symbol* s = newSym(Symbol::GLOBAL, v->name, v->type);
    s->label = "_" + mangle(v->name) + (v->isStatic && staticClash.count(v->name) ? fileTag(curFile) : std::string());
    s->fileStatic = v->isStatic; s->file = curFile;
    s->isConst = v->isConst;
    s->isExtern = v->isExtern;
    s->hasAddr = v->hasAddr; s->addr = v->addr;
    s->reg = v->reg;
    s->var = v;
    v->sym = s;
    scopes[0][v->isStatic ? staticKey(v->name) : v->name] = s;
    if (!v->isExtern) globals.push_back(s);
    else if (!v->hasAddr) s->label = "_" + mangle(v->name);   // defined in hand written asm
  }

  void checkGlobalInit(Decl::Var* v) {
    initCheck(v->type, v->init, v->tok, true);
  }

  // ------------------------------------------------------------------ initialisers
  bool isAddressConst(Expression* e) {
    if (auto* c = dynamic_cast<Expr::Cast*>(e)) return isAddressConst(c->e.get());
    if (auto* g = dynamic_cast<Expr::Group*>(e)) return isAddressConst(g->e.get());
    if (auto* l = dynamic_cast<Expr::Literal*>(e)) return l->kind == Expr::Literal::STR;
    if (auto* u = dynamic_cast<Expr::Unary*>(e)) {
      if (u->op != AMPERSAND) return false;
      Expression* x = u->e.get();
      while (true) {
        if (auto* f = dynamic_cast<Expr::Field*>(x)) { if (f->arrow) return false; x = f->base.get(); }
        else if (auto* ix = dynamic_cast<Expr::Index*>(x)) { if (!ix->index->isConst) return false; x = ix->base.get(); }
        else if (auto* cc = dynamic_cast<Expr::Cast*>(x)) x = cc->e.get();          // array to pointer decay of an inner dimension
        else break;
      }
      auto* v = dynamic_cast<Expr::Var*>(x);
      return v && v->sym && v->sym->kind == Symbol::GLOBAL;
    }
    if (auto* v = dynamic_cast<Expr::Var*>(e)) {
      if (v->sym && v->sym->kind == Symbol::FUNC) return true;                       // function address
      return v->sym && v->sym->kind == Symbol::GLOBAL && v->ty && v->ty->isArray();
    }
    if (auto* b = dynamic_cast<Expr::Binary*>(e)) {
      if (b->op != OP_PLUS && b->op != OP_MINUS) return false;
      return (isAddressConst(b->l.get()) && b->r->isConst) || (b->op == OP_PLUS && b->l->isConst && isAddressConst(b->r.get()));
    }
    return false;
  }

  // Turns an initializer list of an array / struct / union into a positional one: designators (`.b = 2`, `[3] = x`, `.a.x = 1`)
  // are resolved, the entries nobody names stay null (= zero), a union gets its one value and the index of its member.
  void positional(Type* t, Expr::Array* lst) {
    const bool uni = t->isStruct() && t->sdef->isUnion;
    if (lst->desig.empty() && !uni) return;
    lst->desig.resize(lst->elems.size());
    const size_t n = t->isArray() ? t->count : t->sdef->members.size();
    std::vector<expr_t> slots(n);
    size_t cur = 0, used = 0;
    int pick = 0;
    for (size_t i = 0; i < lst->elems.size(); i++) {
      std::vector<Expr::Array::Desig> chain = lst->desig[i];
      size_t slot;
      if (chain.empty()) {
        slot = cur;
        if (uni ? i > 0 : slot >= n) fail(lst->tok, "too many initializers for " + Types::str(t));
      } else {
        auto& d0 = chain[0];
        if (t->isArray()) {
          if (d0.field) fail(d0.tok, "'." + d0.name + "' designator in an array initializer");
          if (d0.index < 0 || (uint32_t)d0.index >= n) fail(d0.tok, "index " + std::to_string(d0.index) + " is out of range for " + Types::str(t));
          slot = (size_t)d0.index;
        } else {
          if (!d0.field) fail(d0.tok, "'[index]' designator in a " + std::string(t->sdef->isUnion ? "union" : "struct") + " initializer");
          const Member* m = t->sdef->find(d0.name);
          if (!m) {
            const Member* am = Types::viaAnon(t->sdef, d0.name);          // `.a = 1` where a lives in an unnamed union: .<unnamed>.a
            if (!am) fail(d0.tok, Types::str(t) + " has no member '" + d0.name + "'");
            Expr::Array::Desig up; up.field = true; up.name = am->name; up.tok = d0.tok;
            chain.insert(chain.begin(), up);
            m = am;
          }
          slot = (size_t)(m - t->sdef->members.data());
        }
      }
      cur = slot + 1; used = std::max(used, cur);
      if (chain.size() > 1) {                                             // `.a.x = v`: into the (new or already given) list of member a
        Type* et = t->isArray() ? t->base : t->sdef->members[slot].type;
        auto* sub = dynamic_cast<Expr::Array*>(slots[slot].get());
        if (!sub || !(et->isArray() || et->isStruct())) {
          if (!(et->isArray() || et->isStruct())) fail(chain[1].tok, "cannot designate into " + Types::str(et));
          auto na = std::make_shared<Expr::Array>(std::vector<expr_t>());
          na->tok = lst->elems[i]->tok;
          slots[slot] = na; sub = na.get();
        }
        sub->desig.resize(sub->elems.size());
        sub->elems.push_back(lst->elems[i]);
        sub->desig.push_back(std::vector<Expr::Array::Desig>(chain.begin() + 1, chain.end()));
      } else slots[slot] = lst->elems[i];
      pick = (int)slot;
    }
    lst->desig.clear();
    if (uni) {
      lst->elems.clear();
      lst->member = pick;
      if (slots[pick]) lst->elems.push_back(slots[pick]);
      return;
    }
    slots.resize(used);
    lst->elems = std::move(slots);
  }

  void initCheck(Type* t, expr_t& init, const token_t& where, bool global) {
    if (auto* lst = dynamic_cast<Expr::Array*>(init.get())) {
      if (t->isArray() || t->isStruct()) positional(t, lst);
      if (t->isArray()) {
        if (lst->elems.size() > t->count) fail(lst->tok, "too many initializers (" + std::to_string(lst->elems.size()) + ") for " + Types::str(t));
        for (auto& e : lst->elems) if (e) initCheck(t->base, e, where, global);
      } else if (t->isStruct() && t->sdef->isUnion) {
        if (!lst->elems.empty()) initCheck(t->sdef->members[lst->member].type, lst->elems[0], where, global);
      } else if (t->isStruct()) {
        auto& ms = t->sdef->members;
        if (lst->elems.size() > ms.size()) fail(lst->tok, "too many initializers for " + Types::str(t));
        for (size_t i = 0; i < lst->elems.size(); i++) if (lst->elems[i]) initCheck(ms[i].type, lst->elems[i], where, global);
      } else {
        if (lst->elems.size() != 1) fail(lst->tok, "scalar initializer needs exactly one value");
        initCheck(t, lst->elems[0], where, global);
      }
      lst->ty = t;
      return;
    }
    // char s[] = "text"
    if (t->isArray()) {
      auto* lit = dynamic_cast<Expr::Literal*>(init.get());
      if (lit && lit->kind == Expr::Literal::STR && t->base->size() == 1) {
        if (lit->bytes.size() > t->count) fail(lit->tok, "string is too long for " + Types::str(t));
        lit->ty = t;
        return;
      }
      fail(init->tok, "array initializer must be a { list } or a string");
    }
    if (t->isStruct()) {
      if (global) fail(init->tok, "struct initializer must be a { list }");
      coerce(init, t, init->tok, "initialization");        // local: copy from another struct of the same type
      return;
    }
    coerce(init, t, init->tok, "initialization");
    if (global && !init->isConst && !init->fconst && !isAddressConst(init.get())) fail(init->tok, "initializer of a global must be a constant");
  }

  // ------------------------------------------------------------------ functions
  void checkFunc(Decl::Func* d) {
    FuncInfo* f = d->info;
    fn = f;
    curOff = 0;
    loopDepth = switchDepth = 0;
    gotoTargets.clear(); gotos.clear();
    curBody = d->body.get(); addrDone = false; addrNames.clear(); walkSeq = 0;
    scopes.emplace_back();

    f->params.clear();
    if (!d->isNaked) {
      for (auto& p : d->params) {
        Symbol* s = newSym(Symbol::PARAM, p.name, p.type);
        s->off = curOff; curOff += p.type->size();
        s->used = true;
        if (scopes.back().count(p.name)) err(p.tok, "duplicate parameter '" + p.name + "'");
        scopes.back()[p.name] = s;
        f->params.push_back(s);
      }
    }
    f->frame = curOff;
    try { block(static_cast<Stmt::Block*>(d->body.get()), false); } catch (Abort&) {}

    for (auto& g : gotos) if (!gotoTargets.count(g.first)) err(g.second, "label '" + g.first + "' used but not defined");
    f->labels.assign(gotoTargets.begin(), gotoTargets.end());
    scopes.pop_back();
    fn = nullptr;
  }

  int allocLocal(Symbol* s) {
    s->off = curOff;
    curOff += std::max<uint32_t>(1, s->type->size());
    if (curOff > fn->frame) fn->frame = curOff;
    return s->off;
  }

  void block(Stmt::Block* b, bool scope = true) {
    int saveOff = curOff;
    if (scope) scopes.emplace_back();
    for (auto& s : b->body) {
      try { stmt(s); } catch (Abort&) {}
    }
    if (scope) { scopes.pop_back(); curOff = saveOff; }          // without its own scope the slots stay taken (the caller frees them)
  }

  void cond(expr_t& e) {
    value(e);
    if (!e->ty->isScalar()) fail(e->tok, "condition must be an integer or pointer, not " + Types::str(e->ty));
  }

  void stmt(stmt_t& s) {
    Statement* p = s.get();
    if (!p) return;
    if (auto* b = dynamic_cast<Stmt::Block*>(p)) { block(b); return; }
    if (auto* e = dynamic_cast<Stmt::ExprStmt*>(p)) { expr(e->e); dropBits(e->e); return; }
    if (auto* v = dynamic_cast<Decl::Var*>(p)) { localVar(v); return; }
    if (auto* i = dynamic_cast<Stmt::If*>(p)) {
      cond(i->cond);
      scoped(i->then);
      if (i->els) scoped(i->els);
      return;
    }
    if (dynamic_cast<Stmt::While*>(p) || dynamic_cast<Stmt::Do*>(p) || dynamic_cast<Stmt::For*>(p)) {
      const int lv = p->optLevel >= 0 ? p->optLevel : (fn && fn->decl && fn->decl->optLevel >= 0 ? fn->decl->optLevel : optLevel);
      if (lv >= 3) if (stmt_t r = promoteGlobals(s)) { s = r; stmt(s); return; }
    }
    if (auto* w = dynamic_cast<Stmt::While*>(p)) {
      cond(w->cond);
      loopDepth++; scoped(w->body); loopDepth--;
      return;
    }
    if (auto* d = dynamic_cast<Stmt::Do*>(p)) {
      loopDepth++; scoped(d->body); loopDepth--;
      cond(d->cond);
      return;
    }
    if (auto* f = dynamic_cast<Stmt::For*>(p)) {
      int saveOff = curOff;
      const int lv = f->optLevel >= 0 ? f->optLevel : (fn && fn->decl && fn->decl->optLevel >= 0 ? fn->decl->optLevel : optLevel);
      if (lv >= 1) if (stmt_t r = idiomLoop(f, lv)) { s = r; stmt(s); return; }
      if (lv >= 2) walkLoop(f);
      if (lv >= 2) eqLoop(f);
      scopes.emplace_back();
      if (auto* ib = dynamic_cast<Stmt::Block*>(f->init.get())) block(ib, false);          // `for (uint8_t i = 0, j = 1; ...)`: several declarations share the scope of the loop
      else if (f->init) stmt(f->init);
      if (f->cond) cond(f->cond);
      if (f->step) { expr(f->step); dropBits(f->step); }
      loopDepth++; scoped(f->body); loopDepth--;
      scopes.pop_back();
      curOff = saveOff;
      return;
    }
    if (auto* r = dynamic_cast<Stmt::Return*>(p)) {
      if (fn->ret->isVoid()) {
        if (r->value) err(r->tok, "void function '" + fn->name + "' returns a value");
      } else if (!r->value) {
        warn(r->tok, "non-void function '" + fn->name + "' returns nothing");
      } else coerce(r->value, fn->ret, r->tok, "return");
      return;
    }
    if (dynamic_cast<Stmt::Break*>(p)) { if (!loopDepth && !switchDepth) err(p->tok, "break outside of a loop or switch"); return; }
    if (dynamic_cast<Stmt::Continue*>(p)) { if (!loopDepth) err(p->tok, "continue outside of a loop"); return; }
    if (auto* g = dynamic_cast<Stmt::Goto*>(p)) { gotos.push_back({g->name, g->tok}); return; }
    if (auto* l = dynamic_cast<Stmt::Label*>(p)) {
      if (!gotoTargets.insert(l->name).second) err(l->tok, "duplicate label '" + l->name + "'");
      return;
    }
    if (auto* sw = dynamic_cast<Stmt::Switch*>(p)) {
      cond(sw->cond);
      if (!sw->cond->ty->isInt()) err(sw->tok, "switch needs an integer");
      switches.push_back(sw); switchDepth++;
      sw->cases.clear();
      scoped(sw->body);
      switchDepth--; switches.pop_back();
      return;
    }
    if (auto* c = dynamic_cast<Stmt::Case*>(p)) {
      if (switches.empty()) fail(c->tok, "case outside of a switch");
      auto* sw = switches.back();
      for (auto* o : sw->cases) {
        if (o->isDefault && c->isDefault) err(c->tok, "duplicate default");
        if (!o->isDefault && !c->isDefault && o->cv == c->cv) err(c->tok, "duplicate case " + std::to_string(c->cv));
      }
      if (!c->isDefault && !fits(c->cv, sw->cond->ty) && !(sw->cond->ty->width() == 2 && c->cv >= -32768 && c->cv <= 65535))
        warn(c->tok, "case value " + std::to_string(c->cv) + " does not fit " + Types::str(sw->cond->ty));
      sw->cases.push_back(c);
      return;
    }
    if (auto* a = dynamic_cast<Stmt::Asm*>(p)) { asmRefs(a); return; }
    // typedef / struct / enum declarations inside functions need nothing
  }



  // ------------------------------------------------------------------ globals kept in a local while a loop runs (-O3)
  //   while (n) { x ^= 1; n--; }      ->      { uint8_t t = x; while (n) { t ^= 1; n--; } x = t; }
  // The temporary lives in a register (the frame allocation) where the global needs an LD A,(nn) / LD (nn),A round trip every round. Only for a
  // scalar nothing else can reach while the loop runs: not volatile, `&` taken nowhere in the program, not named by an interrupt handler (or
  // what one calls) or by any asm text, and a loop without a call, `goto`, label, asm or `return`. A variable that something outside the program
  // changes (an interrupt handler written in asm, hardware) has to be `volatile`, as everywhere else in C.
  std::set<std::string> promoAddr, promoIsr;
  std::string promoAsm;
  bool promoOpaque = false;
  int promoSeq = 0;
  // profitability: a transformation that only pays when the register allocation finds room for what it adds (a promoted global, a walking
  // pointer) is "speculative": the compiler builds a function with and without each of them and keeps the cheaper code (Compile in Compiler.h).
  //   specMask[function label]: bit i set = the i-th speculative transformation of that function (in source order) may be done; no entry = all of them
  //   specCount[function label]: how many the function has (filled in while the program is analysed)
public:
  std::map<std::string, uint32_t> specMask;
  std::map<std::string, int> specCount;
private:
  bool specAllowed(int* index = nullptr) {
    const int idx = specCount[fn->label]++;
    if (index) *index = idx;
    auto mk = specMask.find(fn->label);
    return mk == specMask.end() || idx >= 32 || (mk->second >> idx & 1);
  }

  void promoInfo(std::vector<stmt_t>& prog) {
    promoAddr.clear(); promoIsr.clear(); promoAsm.clear(); promoOpaque = false;
    std::map<std::string, std::set<std::string>> names, calls;                  // function -> the names in its body, the functions it calls
    std::map<std::string, bool> indirect;
    auto root = [](Expression* e) -> Expr::Var* {
      for (;;) {
        e = Walk::strip(e);
        if (auto* f = dynamic_cast<Expr::Field*>(e)) e = f->base.get();
        else if (auto* ix = dynamic_cast<Expr::Index*>(e)) e = ix->base.get();
        else return dynamic_cast<Expr::Var*>(e);
      }
    };
    auto node = [&](const std::string& fname, Expression* x) {
      if (auto* u = dynamic_cast<Expr::Unary*>(x)) { if (u->op == AMPERSAND) if (auto* v = root(u->e.get())) promoAddr.insert(v->name); }
      else if (auto* v = dynamic_cast<Expr::Var*>(x)) names[fname].insert(v->name);
      else if (auto* c = dynamic_cast<Expr::Invoke*>(x)) {
        if (auto* cv = dynamic_cast<Expr::Var*>(Walk::strip(c->callee.get()))) calls[fname].insert(cv->name); else indirect[fname] = true;
      }
    };
    for (auto& st : prog) {
      if (auto* f = dynamic_cast<Decl::Func*>(st.get())) {
        if (!f->body) continue;
        Walk::stmt(f->body, [&](Expression* x) { node(f->name, x); }, [&](Statement* sx) {
          if (auto* a = dynamic_cast<Stmt::Asm*>(sx)) promoAsm += a->text + "\n";
        });
      } else if (auto* v = dynamic_cast<Decl::Var*>(st.get())) { if (v->init) Walk::expr(v->init, [&](Expression* x) { node("", x); }); }
    }
    // the closure of what the interrupt handlers can reach
    std::set<std::string> todo, seen;
    for (auto& st : prog) if (auto* f = dynamic_cast<Decl::Func*>(st.get())) if (f->body && f->isInterrupt) todo.insert(f->name);
    while (!todo.empty()) {
      std::string fnn = *todo.begin(); todo.erase(todo.begin());
      if (!seen.insert(fnn).second) continue;
      for (auto& nm : names[fnn]) promoIsr.insert(nm);
      if (indirect[fnn]) promoOpaque = true;
      for (auto& c : calls[fnn]) todo.insert(c);
    }
  }

  stmt_t promoteGlobals(stmt_t& s) {
    if (promoOpaque || !fn) { if (promoOpaque && fn) rep("promote", "SKIPPED", "every loop", "an interrupt handler makes an indirect call: any global may change under the loop", nullptr); return nullptr; }
    Statement* loop = s.get();
    struct Quiet { bool& r; bool old; ~Quiet() { r = old; } } quiet{repQuiet, repQuiet};
    if (loop == promoLoop) repQuiet = true;
    bool ok = true;
    std::string stop;                                                            // why the loop is left alone (report)
    auto stopFor = [&](const char* w) { if (stop.empty()) stop = w; };
    std::vector<std::string> order;
    std::set<std::string> seenN, written, declared;
    // a loop with a call, a jump out, a label or asm is left alone; the writes tell what has to be stored back
    Walk::stmt(s, [&](Expression* e) {
      if (dynamic_cast<Expr::Invoke*>(e)) { ok = false; stopFor("it contains a call"); }
      else if (auto* v = dynamic_cast<Expr::Var*>(e)) { if (seenN.insert(v->name).second) order.push_back(v->name); }
      else if (auto* a = dynamic_cast<Expr::Assign*>(e)) { if (auto* t = dynamic_cast<Expr::Var*>(Walk::strip(a->target.get()))) written.insert(t->name); }
      else if (auto* u = dynamic_cast<Expr::Unary*>(e)) { if (u->op == OP_INC || u->op == OP_DEC) if (auto* t = dynamic_cast<Expr::Var*>(Walk::strip(u->e.get()))) written.insert(t->name); }
      else if (auto* sx = dynamic_cast<Expr::Suffix*>(e)) { if (auto* t = dynamic_cast<Expr::Var*>(Walk::strip(sx->e.get()))) written.insert(t->name); }
    }, [&](Statement* st) {
      if (dynamic_cast<Stmt::Label*>(st) || dynamic_cast<Stmt::Goto*>(st) || dynamic_cast<Stmt::Asm*>(st) || dynamic_cast<Stmt::Return*>(st)) {
        ok = false;
        stopFor(dynamic_cast<Stmt::Asm*>(st) ? "it contains asm" : dynamic_cast<Stmt::Return*>(st) ? "it contains a return" : "it contains a label or goto");
      }
      if (auto* d = dynamic_cast<Decl::Var*>(st)) declared.insert(d->name);
    });
    if (!ok && !Report::on()) return nullptr;
    std::vector<std::pair<std::string, Symbol*>> cands;
    for (auto& nm : order) {
      Symbol* sy = lookup(nm);
      if (!sy || sy->kind != Symbol::GLOBAL || !sy->type || sy->var == nullptr) continue;
      Type* t = sy->type;
      const char* why = nullptr;                                               // the first reason a global cannot be kept in a local while the loop runs
      if (sy->isVolatile || t->isVolatile) why = "volatile: every access has to happen";
      else if (sy->isConst || t->isConst) why = "const";
      else if (sy->isExtern) why = "extern: defined outside this program";
      else if (sy->hasAddr) why = "fixed address (__at)";
      else if (!sy->reg.empty()) why = "already lives in a register (#pragma reg)";
      else if (!t->isScalar()) continue;                                       // an array or struct: never a candidate, not worth a line
      else if (t->isFloat() || t->width() > 2 || t->width() < 1) why = "floats are not promoted (a float does not fit a register pair)";
      else if (declared.count(nm)) continue;
      else if (promoAddr.count(nm)) why = "its address is taken (&) somewhere in the program";
      else if (promoIsr.count(nm)) why = "an interrupt handler (or what it calls) uses it";
      else if (promoAsm.find(nm) != std::string::npos) why = "asm text names it";
      if (why) { if (ok) rep("promote", "SKIPPED", nm, why, loop->tok); continue; }
      cands.push_back({nm, sy});
    }
    if (!ok) {
      if (!cands.empty()) { std::string names; for (auto& c : cands) names += (names.empty() ? "" : ", ") + c.first; rep("promote", "SKIPPED", names, "loop not eligible: " + stop, loop->tok); }
      return nullptr;
    }
    if (cands.empty()) return nullptr;
    int specIdx = -1;
    if (!specAllowed(&specIdx)) return nullptr;                                  // the profitability check (Compile) decided against it for this loop
    if (Report::on()) {
      std::string names;
      for (auto& c : cands) names += (names.empty() ? "" : ", ") + c.first + (written.count(c.first) ? " (written back)" : "");
      rep("promote", "CONSIDERED", names, "", loop->tok, specIdx);
    }
    auto blk = std::make_shared<Stmt::Block>();
    blk->tok = loop->tok;
    std::map<std::string, std::string> rename;
    for (auto& c : cands) {
      std::string tn = "$g" + std::to_string(promoSeq++);
      rename[c.first] = tn;
      auto d = std::make_shared<Decl::Var>();
      d->tok = loop->tok; d->name = tn; d->type = c.second->type;
      auto init = std::make_shared<Expr::Var>(c.first); init->tok = loop->tok;
      d->init = init;
      blk->body.push_back(d);
    }
    Walk::stmt(s, [&](Expression* e) {
      if (auto* v = dynamic_cast<Expr::Var*>(e)) { auto it = rename.find(v->name); if (it != rename.end()) v->name = it->second; }
    }, nullptr);
    blk->body.push_back(s);
    promoLoop = loop;
    for (auto& c : cands) {
      if (!written.count(c.first)) continue;
      auto tv = std::make_shared<Expr::Var>(rename[c.first]); tv->tok = loop->tok;
      auto gv = std::make_shared<Expr::Var>(c.first); gv->tok = loop->tok;
      auto as = std::make_shared<Expr::Assign>(ASSIGN, gv, tv); as->tok = loop->tok;
      auto es = std::make_shared<Stmt::ExprStmt>(as); es->tok = loop->tok;
      blk->body.push_back(es);
    }
    return blk;
  }

  // ------------------------------------------------------------------ loops that are block operations
  //   for (i = c; i < N; i++) D[i] = S[i];      ->   memcpy: LDIR (a forward byte copy is what the loop does too, overlap included)
  //   for (i = c; i < N; i++) A[i] = value;     ->   memset (bytes, 16 or more of them, the value does not change while the loop runs)
  //   N is a constant, or (c = 0) an unsigned local of the counter's size: then the block operation sits behind `if (n)`, LDIR with BC = 0 would copy 64 K.
  stmt_t idiomLoop(Stmt::For* f, int level) {
    if (!f->cond || !f->step || !f->init || !f->body || !fn) return nullptr;
    Decl::Var* iv = nullptr;
    if (auto* b = dynamic_cast<Stmt::Block*>(f->init.get())) { if (b->body.size() != 1) return nullptr; iv = dynamic_cast<Decl::Var*>(b->body[0].get()); }
    else iv = dynamic_cast<Decl::Var*>(f->init.get());
    if (!iv || !iv->init || iv->isStatic || iv->isConst || iv->isExtern || iv->hasAddr || !iv->type || !iv->type->isInt() || iv->type->isVolatile || iv->type->width() > 2) return nullptr;
    const std::string i = iv->name;
    auto isName = [](Expression* e, const std::string& n) { auto* v = dynamic_cast<Expr::Var*>(Walk::strip(e)); return v && v->name == n; };
    auto* c0 = dynamic_cast<Expr::Literal*>(Walk::strip(iv->init.get()));
    auto* cmp = dynamic_cast<Expr::Binary*>(Walk::strip(f->cond.get()));
    if (!c0 || c0->kind != Expr::Literal::NUM || c0->value < 0 || !cmp || cmp->op != OP_LESS || !isName(cmp->l.get(), i)) return nullptr;
    bool stepOk = false;
    if (auto* sx = dynamic_cast<Expr::Suffix*>(Walk::strip(f->step.get()))) stepOk = sx->op == OP_INC && isName(sx->e.get(), i);
    else if (auto* ux = dynamic_cast<Expr::Unary*>(Walk::strip(f->step.get()))) stepOk = ux->op == OP_INC && isName(ux->e.get(), i);
    if (!stepOk) return nullptr;
    // the one statement of the body
    Statement* bs = f->body.get();
    while (auto* bb = dynamic_cast<Stmt::Block*>(bs)) { if (bb->body.size() != 1) return nullptr; bs = bb->body[0].get(); }
    auto* es = dynamic_cast<Stmt::ExprStmt*>(bs);
    auto* as = es ? dynamic_cast<Expr::Assign*>(Walk::strip(es->e.get())) : nullptr;
    if (!as || as->op != ASSIGN) return nullptr;
    auto* dx = dynamic_cast<Expr::Index*>(Walk::strip(as->target.get()));
    auto* dv = dx ? dynamic_cast<Expr::Var*>(Walk::strip(dx->base.get())) : nullptr;
    if (!dv || !isName(dx->index.get(), i) || dv->name == i) return nullptr;
    // a base that cannot move while the block operation runs
    auto baseOk = [&](Expr::Var* bv, Type*& elem) {
      Symbol* sy = lookup(bv->name);
      if (!sy || sy->isVolatile || !sy->reg.empty() || sy->hasAddr || !sy->type || !sy->type->base) return false;
      Type* t = sy->type;
      if (!(t->isArray() || t->isPtr()) || t->base->isArray() || t->base->isVolatile || t->base->size() == 0) return false;
      if (t->isPtr() && ((sy->kind != Symbol::LOCAL && sy->kind != Symbol::PARAM) || addressTaken(bv->name))) return false;
      elem = t->base;
      return true;
    };
    Type* de = nullptr;
    const std::string sub = dv->name + "[" + i + "] = ...";
    if (!baseOk(dv, de) || de->isConst || !(de->isInt() || de->isPtr())) { rep("block", "SKIPPED", sub, "the destination '" + dv->name + "' is not a plain array or an unchanged local pointer of integers / pointers (volatile, register, const, global pointer, address taken)", f->tok); return nullptr; }
    const uint32_t w = de->size();
    // how many elements
    expr_t count;
    int64_t cnt = -1;
    std::string nName;
    if (auto* nl = dynamic_cast<Expr::Literal*>(Walk::strip(cmp->r.get()))) {
      if (nl->kind != Expr::Literal::NUM) return nullptr;
      const int64_t maxv = iv->type->isSigned() ? (iv->type->width() == 1 ? 127 : 32767) : (iv->type->width() == 1 ? 255 : 65535);
      cnt = (int64_t)nl->value - c0->value;
      if (nl->value > maxv || cnt < 2 || cnt * w > 65535) { rep("block", "SKIPPED", sub, nl->value > maxv ? "the bound does not fit the counter's type" : cnt < 2 ? "fewer than 2 elements: a plain store is cheaper than setting up a block operation" : "more than 64 K bytes", f->tok); return nullptr; }
    } else if (auto* nv = dynamic_cast<Expr::Var*>(Walk::strip(cmp->r.get()))) {
      Symbol* sy = lookup(nv->name);
      if (c0->value != 0 || !sy || (sy->kind != Symbol::LOCAL && sy->kind != Symbol::PARAM) || sy->isVolatile || !sy->reg.empty() || !sy->type || !sy->type->isInt() || sy->type->isSigned() ||
          sy->type->width() != iv->type->width() || sy->type->isVolatile || addressTaken(nv->name) || nv->name == i || nv->name == dv->name) {
        rep("block", "SKIPPED", sub, "the count '" + nv->name + "' is not an unsigned local of the counter's size starting from 0 (or something else changes it)", f->tok);
        return nullptr;
      }
      nName = nv->name;
    } else return nullptr;
    // copy or fill
    expr_t valueE = as->value;
    auto* sx = dynamic_cast<Expr::Index*>(Walk::strip(valueE.get()));
    auto* sv = sx ? dynamic_cast<Expr::Var*>(Walk::strip(sx->base.get())) : nullptr;
    bool copy = sv && isName(sx->index.get(), i) && sv->name != i;
    auto mkVar = [&](const std::string& n) { auto r = std::make_shared<Expr::Var>(n); r->tok = f->tok; return r; };
    auto bytePtr = [&](const std::string& base) {
      auto ix = std::make_shared<Expr::Index>(mkVar(base), numLit((int32_t)c0->value, f->tok));
      ix->tok = f->tok;
      return byteAddr(ix, f->tok);
    };
    auto byteCount = [&]() -> expr_t {
      if (cnt >= 0) return numLit((int32_t)(cnt * w), f->tok);
      auto cst = std::make_shared<Expr::Cast>(Types::U16(), mkVar(nName)); cst->tok = f->tok;
      if (w == 1) return cst;
      auto m = std::make_shared<Expr::Binary>(STAR, cst, numLit((int32_t)w, f->tok)); m->tok = f->tok;
      return m;
    };
    std::vector<stmt_t> out;
    if (copy) {
      Type* se = nullptr;
      if (!baseOk(sv, se) || !(se->isInt() || se->isPtr()) || se->size() != w || sv->name == dv->name) {
        rep("block", "SKIPPED", sub, "the source '" + sv->name + "' is not a plain array or an unchanged local pointer with the same element size (or it is the destination)", f->tok);
        return nullptr;
      }
      callStmt("zz_memcpy", {bytePtr(dv->name), bytePtr(sv->name), byteCount()}, f->tok, out);
    } else {
      if (w != 1 || level < 2 || !de->isInt() || (cnt >= 0 && cnt < 16)) {
        rep("block", "SKIPPED", sub, w != 1 ? "a fill is only done for byte elements" : level < 2 ? "a fill needs -O2" : !de->isInt() ? "not an integer array" : "fewer than 16 bytes: a block fill does not pay below that", f->tok);
        return nullptr;
      }
      // the value: constants and plain variables other than the counter and the array, no side effects, nothing volatile
      bool inv = true;
      Walk::expr(valueE, [&](Expression* e) {
        if (auto* v = dynamic_cast<Expr::Var*>(e)) {
          Symbol* sy = lookup(v->name);
          if (v->name == i || v->name == dv->name || !sy || sy->kind == Symbol::FUNC || sy->isVolatile || !sy->reg.empty() || !sy->type || !sy->type->isScalar() || sy->type->isVolatile) inv = false;
        } else if (dynamic_cast<Expr::Literal*>(e) == nullptr && dynamic_cast<Expr::Binary*>(e) == nullptr && dynamic_cast<Expr::Group*>(e) == nullptr && dynamic_cast<Expr::Cast*>(e) == nullptr) {
          auto* u = dynamic_cast<Expr::Unary*>(e);
          if (!u || (u->op != OP_MINUS && u->op != OP_PLUS && u->op != BIT_NOT && u->op != OP_NOT)) inv = false;
        }
        if (auto* l = dynamic_cast<Expr::Literal*>(e)) if (l->kind != Expr::Literal::NUM && l->kind != Expr::Literal::CHR) inv = false;
      });
      if (!inv) { rep("block", "SKIPPED", sub, "the stored value is not loop invariant (it uses the counter, the array, a volatile, a call or something else that changes)", f->tok); return nullptr; }
      auto val = std::make_shared<Expr::Cast>(de, valueE); val->tok = f->tok;
      callStmt("zz_memset", {bytePtr(dv->name), val, byteCount()}, f->tok, out);
    }
    rep("block", "APPLIED", dv->name + "[" + i + "] = " + (copy ? sv->name + "[" + i + "]" : "value") + ", " + (cnt >= 0 ? std::to_string(cnt) : nName) + " elements",
        copy ? "the loop is a forward byte copy: one LDIR (overlap behaves as the loop did)" : "the loop is a fill with a loop invariant byte: LD (HL),A + LDIR", f->tok);
    if (cnt >= 0) { auto blk = std::make_shared<Stmt::Block>(); blk->tok = f->tok; blk->body = out; return blk; }
    auto iff = std::make_shared<Stmt::If>();                                       // if (n) block operation
    iff->tok = f->tok; iff->cond = mkVar(nName); iff->then = out[0];
    return iff;
  }

  // ------------------------------------------------------------------ loops: walk arrays with a pointer
  //   for (T i = c0; i < N; i++) { ... A[i] ... }      ->      for (T i = c0, *$p = &A[c0]; i < N; i++, $p++) { ... $p[0] ... }
  //   `A[i]` costs an address calculation (index * size + base) in every round, `$p[0]` is a pointer that lives in a register pair.
  //   Only where it cannot change what the loop does: i is a plain local that only the step changes, N a constant the counter
  //   never overflows, A an array or a local pointer that stays as it is. Done on the tree before it is typed.
  std::set<std::string> addrNames;                 // names whose address is taken (&x) somewhere in the function
  bool addrDone = false;
  Statement* curBody = nullptr;
  int walkSeq = 0;

  bool addressTaken(const std::string& n) {
    if (!addrDone) {
      addrDone = true;
      stmt_t root(std::shared_ptr<Statement>(), curBody);                      // not owned: just a way to hand the pointer on
      Walk::stmt(root, [&](Expression* e) {
        if (auto* u = dynamic_cast<Expr::Unary*>(e)) if (u->op == AMPERSAND) if (auto* v = dynamic_cast<Expr::Var*>(Walk::strip(u->e.get()))) addrNames.insert(v->name);
      }, nullptr);
    }
    return addrNames.count(n) > 0;
  }

  // ------------------------------------------------------------------ loops: a 16 bit counter that ends on an equality
  //   for (T i = c0; i < K; i++) { ... }   ->   the test `i != K`        (T 16 bits wide)
  //   i starts at a constant c0 <= K, K fits the type (so i++ never wraps before it gets there), and nothing but the step changes i:
  //   then i takes every value from c0 to K, and `i < K` is false exactly when `i == K`. A 16 bit `!=` against a constant is
  //   `LD A,C ; CP lo ; JR NZ ; LD A,B ; CP hi ; JR NZ`: 23 T-states while the low bytes differ, the `<` test needs 34 every round.
  void eqLoop(Stmt::For* f) {
    if (!f->cond || !f->step || !f->init || !f->body || !fn) return;
    Decl::Var* iv = nullptr;
    if (auto* b = dynamic_cast<Stmt::Block*>(f->init.get())) { if (b->body.size() != 1) return; iv = dynamic_cast<Decl::Var*>(b->body[0].get()); }
    else iv = dynamic_cast<Decl::Var*>(f->init.get());
    auto* c = dynamic_cast<Expr::Binary*>(Walk::strip(f->cond.get()));
    if (!iv || !iv->init || !c || c->op != OP_LESS || iv->isStatic || iv->isConst || iv->isExtern || iv->hasAddr || !iv->type || !iv->type->isInt() || iv->type->isVolatile || iv->type->width() != 2) return;
    const std::string i = iv->name;
    auto isI = [&](Expression* e) { auto* v = dynamic_cast<Expr::Var*>(Walk::strip(e)); return v && v->name == i; };
    auto* c0 = dynamic_cast<Expr::Literal*>(Walk::strip(iv->init.get()));
    auto* cn = dynamic_cast<Expr::Literal*>(Walk::strip(c->r.get()));
    if (!c0 || c0->kind != Expr::Literal::NUM || !cn || cn->kind != Expr::Literal::NUM || !isI(c->l.get())) return;
    const int64_t maxv = iv->type->isSigned() ? 32767 : 65535;
    const std::string eqSub = i + " < " + std::to_string(cn->value);
    if (c0->value < 0 || cn->value < c0->value || cn->value > maxv) { rep("eqloop", "SKIPPED", eqSub, "the counter starts below 0 or above the bound, or the bound does not fit the type: `!=` could miss it", f->tok); return; }
    bool stepOk = false;
    if (auto* sx = dynamic_cast<Expr::Suffix*>(Walk::strip(f->step.get()))) stepOk = sx->op == OP_INC && isI(sx->e.get());
    else if (auto* ux = dynamic_cast<Expr::Unary*>(Walk::strip(f->step.get()))) stepOk = ux->op == OP_INC && isI(ux->e.get());
    else if (auto* ax = dynamic_cast<Expr::Assign*>(Walk::strip(f->step.get()))) {
      auto* one = dynamic_cast<Expr::Literal*>(Walk::strip(ax->value.get()));
      stepOk = ax->op == ASSIGN_PLUS && isI(ax->target.get()) && one && one->kind == Expr::Literal::NUM && one->value == 1;
    }
    if (!stepOk || addressTaken(i)) { rep("eqloop", "SKIPPED", eqSub, !stepOk ? "the step is not `i++` / `i += 1`" : "the address of the counter is taken", f->tok); return; }
    bool ok = true;
    Walk::stmt(f->body, [&](Expression* e) {
      if (auto* a = dynamic_cast<Expr::Assign*>(e)) { if (isI(a->target.get())) ok = false; }
      else if (auto* u = dynamic_cast<Expr::Unary*>(e)) { if ((u->op == OP_INC || u->op == OP_DEC || u->op == AMPERSAND) && isI(u->e.get())) ok = false; }
      else if (auto* sx = dynamic_cast<Expr::Suffix*>(e)) { if (isI(sx->e.get())) ok = false; }
    }, [&](Statement* st) {
      if (dynamic_cast<Stmt::Label*>(st) || dynamic_cast<Stmt::Goto*>(st) || dynamic_cast<Stmt::Asm*>(st)) ok = false;
      if (auto* d = dynamic_cast<Decl::Var*>(st)) if (d->name == i) ok = false;                  // (a shadowing declaration: another variable)
    });
    if (!ok) { rep("eqloop", "SKIPPED", eqSub, "the body changes the counter, takes its address, or has a label / goto / asm", f->tok); return; }
    rep("eqloop", "APPLIED", eqSub + "  ->  " + i + " != " + std::to_string(cn->value), "the counter takes every value up to the bound, so `!=` ends the loop at the same moment; a 16 bit `!=` against a constant is cheaper than `<`", f->tok);
    c->op = OP_NOT_EQUAL;
  }

  void walkLoop(Stmt::For* f) {
    if (!f->cond || !f->step || !f->init || !f->body || !fn) return;
    // i = c0; i < N (or <=); i++
    Decl::Var* iv = nullptr;
    std::vector<stmt_t>* inits = nullptr;
    if (auto* b = dynamic_cast<Stmt::Block*>(f->init.get())) inits = &b->body;
    auto* c = dynamic_cast<Expr::Binary*>(Walk::strip(f->cond.get()));
    if (!c || (c->op != OP_LESS && c->op != OP_LESS_OR_EQUAL)) return;
    auto* cv = dynamic_cast<Expr::Var*>(Walk::strip(c->l.get()));
    auto* cn = dynamic_cast<Expr::Literal*>(Walk::strip(c->r.get()));
    if (!cv || !cn || cn->kind != Expr::Literal::NUM) return;
    const std::string i = cv->name;
    auto isI = [&](Expression* e) { auto* v = dynamic_cast<Expr::Var*>(Walk::strip(e)); return v && v->name == i; };
    if (inits) { for (auto& st : *inits) if (auto* d = dynamic_cast<Decl::Var*>(st.get())) if (d->name == i) iv = d; }
    else iv = dynamic_cast<Decl::Var*>(f->init.get());
    if (!iv || iv->name != i || !iv->init || iv->isStatic || iv->isConst || iv->isExtern || iv->hasAddr) return;
    Type* it = iv->type;
    if (!it || !it->isInt() || it->isVolatile || it->width() > 2) return;
    auto* c0 = dynamic_cast<Expr::Literal*>(Walk::strip(iv->init.get()));
    if (!c0 || c0->kind != Expr::Literal::NUM) return;
    const int64_t lo = c0->value, N = cn->value, maxv = it->isSigned() ? (it->width() == 1 ? 127 : 32767) : (it->width() == 1 ? 255 : 65535);
    const int64_t last = c->op == OP_LESS ? N - 1 : N;                     // the largest value the body sees
    if (lo < 0 || last < lo || last >= maxv) return;                       // empty, or i++ could wrap at the end
    bool stepOk = false;
    if (auto* sx = dynamic_cast<Expr::Suffix*>(Walk::strip(f->step.get()))) stepOk = sx->op == OP_INC && isI(sx->e.get());
    else if (auto* ux = dynamic_cast<Expr::Unary*>(Walk::strip(f->step.get()))) stepOk = ux->op == OP_INC && isI(ux->e.get());
    else if (auto* ax = dynamic_cast<Expr::Assign*>(Walk::strip(f->step.get()))) {
      auto* one = dynamic_cast<Expr::Literal*>(Walk::strip(ax->value.get()));
      stepOk = ax->op == ASSIGN_PLUS && isI(ax->target.get()) && one && one->kind == Expr::Literal::NUM && one->value == 1;
    }
    if (!stepOk) return;

    // the body: where is A[i], and does anything change i or A
    bool ok = true;
    std::vector<std::string> order;
    std::map<std::string, std::vector<Expr::Index*>> hits;
    std::set<std::string> touched, declared;
    Walk::stmt(f->body, [&](Expression* e) {
      if (auto* a = dynamic_cast<Expr::Assign*>(e)) { if (auto* v = dynamic_cast<Expr::Var*>(Walk::strip(a->target.get()))) touched.insert(v->name); }
      else if (auto* u = dynamic_cast<Expr::Unary*>(e)) {
        if (u->op == OP_INC || u->op == OP_DEC || u->op == AMPERSAND) if (auto* v = dynamic_cast<Expr::Var*>(Walk::strip(u->e.get()))) touched.insert(v->name);
      } else if (auto* sx = dynamic_cast<Expr::Suffix*>(e)) { if (auto* v = dynamic_cast<Expr::Var*>(Walk::strip(sx->e.get()))) touched.insert(v->name); }
      else if (auto* ix = dynamic_cast<Expr::Index*>(e)) {
        auto* bv = dynamic_cast<Expr::Var*>(Walk::strip(ix->base.get()));
        if (bv && isI(ix->index.get()) && bv->name != i) {
          if (!hits.count(bv->name)) order.push_back(bv->name);
          hits[bv->name].push_back(ix);
        }
      }
    }, [&](Statement* st) {
      if (dynamic_cast<Stmt::Label*>(st) || dynamic_cast<Stmt::Goto*>(st) || dynamic_cast<Stmt::Asm*>(st)) ok = false;
      if (auto* d = dynamic_cast<Decl::Var*>(st)) declared.insert(d->name);
    });
    if (order.empty()) return;                                                 // no A[i] in the body: nothing to walk (not reported)
    if (Report::on()) {
      std::string all;
      for (auto& x : order) all += (all.empty() ? "" : ", ") + x;
      if (!ok) rep("walk", "SKIPPED", all + "[" + i + "]", "the body contains a label, goto or asm", f->tok);
      else if (touched.count(i) || declared.count(i)) rep("walk", "SKIPPED", all + "[" + i + "]", "the body changes or redeclares the counter '" + i + "'", f->tok);
      else if (order.size() != 1) rep("walk", "SKIPPED", all + "[" + i + "]", std::to_string(order.size()) + " arrays are indexed by the counter: a pointer each would not fit in the register pairs", f->tok);
    }
    if (!ok || order.size() != 1 || touched.count(i) || declared.count(i)) return;
    // Only where the pointer can have a register pair to itself. BC / DE are all there is (HL and A carry the expression), so a body that
    // works with 16 bit values (they go through DE), a second array (another pointer) or a 16 bit counter leaves it in the frame, and there
    // an `LD L,(IX+d) ; LD H,(IX+d+1)` pair per use is slower than the index calculation it replaces. A call counts as such a body: it destroys them.
    if (it->width() > 1) { rep("walk", "SKIPPED", order[0] + "[" + i + "]", "16 bit counter: the walking pointer would live in the frame, where each use costs more than the index calculation it replaces", f->tok); return; }
    {
      bool wide = false;
      Walk::stmt(f->body, [&](Expression* e) {
        if (dynamic_cast<Expr::Invoke*>(e)) wide = true;                                   // a call: BC / DE do not survive it (most of the time), and then the pointer would sit in the frame
        else if (auto* l = dynamic_cast<Expr::Literal*>(e)) { if (l->kind == Expr::Literal::NUM && (l->value > 255 || l->value < -128)) wide = true; }
        else if (auto* v = dynamic_cast<Expr::Var*>(e)) {
          if (v->name == i || v->name == order[0]) return;
          Symbol* sy = lookup(v->name);
          if (!sy || sy->kind == Symbol::FUNC || !sy->type) return;
          Type* t = sy->type;
          while (t && (t->isArray()) && t->base) t = t->base;
          if (t && (t->isPtr() || (t->isScalar() && t->width() > 1))) wide = true;
        }
      }, nullptr);
      if (wide) { rep("walk", "SKIPPED", order[0] + "[" + i + "]", "the body has a call, a 16 bit value or another pointer: BC / DE are needed for it and the walking pointer would live in the frame", f->tok); return; }
    }

    // each base: an array, or a local pointer nothing else can change
    std::vector<std::string> bases;
    for (auto& a : order) {
      Symbol* sy = lookup(a);
      if (!sy || declared.count(a) || touched.count(a) || sy->isVolatile || !sy->reg.empty() || sy->hasAddr) continue;
      Type* t = sy->type;
      if (!t || !(t->isArray() || t->isPtr()) || !t->base || t->base->isVoid() || t->base->isArray() || t->base->size() == 0) continue;       // rows of a 2 dimensional array decay on their own
      if (t->isPtr() && ((sy->kind != Symbol::LOCAL && sy->kind != Symbol::PARAM) || addressTaken(a))) continue;
      if (t->isArray() && sy->kind == Symbol::FUNC) continue;
      bases.push_back(a);
    }
    if (bases.empty()) { rep("walk", "SKIPPED", order[0] + "[" + i + "]", "'" + order[0] + "' is not a plain array or an unchanged local pointer (volatile, register variable, __at, changed in the loop, global pointer, or its address is taken)", f->tok); return; }
    int specIdx = -1;
    if (!specAllowed(&specIdx)) return;                                                // the profitability check (Compile) decided against it for this loop

    if (Report::on()) rep("walk", "CONSIDERED", order[0] + "[" + i + "] -> pointer, counter " + i + " from " + std::to_string(lo) + (c->op == OP_LESS ? " to <" : " to <=") + std::to_string(N), "", f->tok, specIdx);
    std::vector<stmt_t> decls;
    expr_t step = f->step;
    for (auto& a : bases) {
      auto mk = [&](Expr::Var* v) { auto r = std::make_shared<Expr::Var>(v->name); r->tok = v->tok; return r; };
      std::string pn = "$p" + std::to_string(walkSeq++);
      // the pointer's type: whatever `&A[0]` is
      auto* baseVar = dynamic_cast<Expr::Var*>(Walk::strip(hits[a][0]->base.get()));
      auto zero = std::make_shared<Expr::Index>(mk(baseVar), numLit(0, f->tok));
      zero->tok = f->tok;
      expr_t probe = std::make_shared<Expr::Unary>(AMPERSAND, zero);
      probe->tok = f->tok;
      Type* pt = nullptr;
      int errs = Diag::errorCount();
      try { value(probe); pt = probe->ty; } catch (Abort&) {}
      if (Diag::errorCount() != errs || !pt || !pt->isPtr()) return;
      auto d = std::make_shared<Decl::Var>();
      d->tok = f->tok; d->name = pn; d->type = pt;
      auto at = std::make_shared<Expr::Index>(mk(baseVar), numLit((int32_t)lo, f->tok));
      at->tok = f->tok;
      auto addr = std::make_shared<Expr::Unary>(AMPERSAND, at);
      addr->tok = f->tok;
      d->init = addr;
      decls.push_back(d);
      auto pv = std::make_shared<Expr::Var>(pn); pv->tok = f->tok;
      auto inc = std::make_shared<Expr::Suffix>(OP_INC, pv); inc->tok = f->tok;
      auto cm = std::make_shared<Expr::Comma>(inc, step);              // the counter step stays last: it is the one in front of the back jump (djnzLoops) cm->tok = f->tok;
      step = cm;
      for (auto* ix : hits[a]) {
        auto bv = std::make_shared<Expr::Var>(pn); bv->tok = ix->tok;
        ix->base = bv;
        ix->index = numLit(0, ix->tok);
      }
    }
    // the new declarations join the loop's own
    if (inits) { for (auto& d : decls) inits->push_back(d); }
    else {
      auto blk = std::make_shared<Stmt::Block>();
      blk->tok = f->tok;
      blk->body.push_back(f->init);
      for (auto& d : decls) blk->body.push_back(d);
      f->init = blk;
    }
    f->step = step;
  }

  void scoped(stmt_t& s) {
    int saveOff = curOff;
    scopes.emplace_back();
    try { stmt(s); } catch (Abort&) {}
    scopes.pop_back();
    curOff = saveOff;
  }

  void asmRefs(Stmt::Asm* a) {
    // {name} refers to a C variable or function
    const std::string& t = a->text;
    for (size_t i = 0; i < t.size(); i++) {
      if (size_t j = Utils::AsmSkip(t, i); j > i) { i = j - 1; continue; }                     // comment, string, 'c'
      if (t[i] != '{') continue;
      size_t e = t.find('}', i);
      if (e == std::string::npos) fail(a->tok, "unterminated { in asm");
      std::string n = Trim(t.substr(i + 1, e - i - 1));
      Symbol* s = lookup(n);
      if (!s) fail(a->tok, "asm refers to unknown name '" + n + "'");
      s->used = true;
      if (s->kind == Symbol::FUNC) noteRef(s->fn);
      bool dup = false;
      for (auto& r : a->refs) if (r.first == n) dup = true;
      if (!dup) a->refs.push_back({n, s});
      i = e;
    }
  }

  void localVar(Decl::Var* v) {
    if (scopes.back().count(v->name)) fail(v->tok, "redefinition of '" + v->name + "' in this scope");
    Symbol* s;
    if (v->isStatic || (v->isConst && !v->type->isScalar())) {
      // static locals and const arrays / structs live in RAM / ROM like globals; a const scalar is an ordinary
      // local whose type is read only, so `const uint16_t x = f();` works
      s = newSym(Symbol::GLOBAL, v->name, v->type);
      s->label = "_" + mangle(fn->name) + fn->tag + "_" + mangle(v->name) + (staticSeq ? "_" + std::to_string(staticSeq) : "");
      staticSeq++;
      s->isConst = v->isConst;
      s->var = v;
      globals.push_back(s);
      if (v->init) initCheck(v->type, v->init, v->tok, true);
    } else {
      s = newSym(Symbol::LOCAL, v->name, v->type);
      if (v->init) initCheck(v->type, v->init, v->tok, false);
      allocLocal(s);
      s->var = v;
    }
    v->sym = s;
    scopes.back()[v->name] = s;

    if (v->init && s->kind == Symbol::LOCAL) {
      auto target = std::make_shared<Expr::Var>(v->name);
      target->tok = v->tok;
      lower(target, v->type, v->init, v->initCode, v->tok);
      for (auto& st : v->initCode) stmt(st);
    }
  }

  // ------------------------------------------------------------------ floats
  // a float constant: its value is rounded to the type; a float_16t one is also an ordinary 16 bit constant (cv = the bit pattern),
  // so loading / storing / initialising it needs nothing new. A float_24t one is only fconst (CodeGen loads A:HL from `fv`).
  static void setFConst(Expression* e, Type* t, double v, bool typed) {
    v = t->kind == Type::F16 ? Float::roundTo16(v) : Float::roundTo24(v);
    e->fconst = true; e->fv = v; e->ty = t; e->typedConst = typed; e->lval = false;
    if (t->kind == Type::F16) { e->isConst = true; e->cv = (int16_t)Float::toF16(v); }
    else { e->isConst = false; e->cv = 0; }
  }

  expr_t floatLit(double v, Type* t, bool typed, const token_t& tok) {
    auto l = std::make_shared<Expr::Literal>(Expr::Literal::FLT, 0);
    l->tok = tok; l->fvalue = v;
    setFConst(l.get(), t, v, typed);
    return l;
  }

  // the value of a constant (float or int) as a double
  static bool constValue(Expression* e, double& v) {
    if (e->fconst) { v = e->fv; return true; }
    if (e->isConst && !e->ty->isFloat()) { v = (double)e->cv; return true; }
    return false;
  }

  // the type a float operation is done in: the wider float type, a plain constant takes the type of the other operand
  Type* floatType(Expression* l, Expression* r) {
    Type *a = l->ty, *b = r->ty;
    if (!a->isFloat()) return b;
    if (!b->isFloat()) return a;
    bool lc = l->fconst && !l->typedConst, rc = r->fconst && !r->typedConst;
    if (lc && !rc) return b;
    if (rc && !lc) return a;
    return (a->kind == Type::F24 || b->kind == Type::F24) ? Types::F24() : Types::F16();
  }

  // `e` converted to type `to` where at least one of the two types is a float (constants are converted now)
  expr_t floatConvert(expr_t e, Type* to, const token_t& tok) {
    Type* from = e->ty;
    double v;
    if (to->isFloat()) {
      if (Types::same(from, to)) return e;
      if (constValue(e.get(), v)) return floatLit(v, to, e->fconst ? e->typedConst : false, e->tok ? e->tok : tok);
    } else if (to->isInt()) {
      if (e->fconst) {
        double t = std::isnan(e->fv) ? 0.0 : std::trunc(e->fv);
        double lo = to->isSigned() ? (to->width() == 1 ? -128.0 : -32768.0) : 0.0, hi = to->width() == 1 ? (to->isSigned() ? 127.0 : 255.0) : (to->isSigned() ? 32767.0 : 65535.0);
        if (t < lo || t > hi) { warn(e->tok ? e->tok : tok, "constant " + std::to_string(e->fv) + " does not fit " + Types::str(to)); t = t < lo ? lo : hi; }
        auto l = std::make_shared<Expr::Literal>(Expr::Literal::NUM, (int32_t)t);
        l->tok = e->tok; l->isConst = true; l->cv = (int32_t)t; l->ty = to; l->typedConst = true;
        return l;
      }
    }
    auto c = std::make_shared<Expr::Cast>(to, e);
    c->tok = e->tok ? e->tok : tok; c->ty = to; c->lval = false;
    return c;
  }

  void checkFloatSlots(const std::vector<Type*>& ps, const token_t& tok) {
    for (size_t i = 0; i < ps.size(); i++) {
      if (ps[i]->kind != Type::F24) continue;
      if (i > 1) fail(tok, "a float_24t parameter must be the first or the second one (it travels in A:HL / C:DE)");
      if (i == 1 && ps.size() > 2) fail(tok, "a second float_24t parameter leaves no register for a third parameter");
    }
  }

  void floatBinary(Expr::Binary* b) {
    TokenT op = b->op;
    Type *lt = b->l->ty, *rt = b->r->ty;
    if (lt->isPtr() || rt->isPtr()) fail(b->tok, "invalid operands to binary operator: " + Types::str(lt) + " and " + Types::str(rt));
    bool cmp = op == OP_EQUAL || op == OP_NOT_EQUAL || op == OP_LESS || op == OP_LESS_OR_EQUAL || op == OP_MORE || op == OP_MORE_OR_EQUAL;
    if (!cmp && op != OP_PLUS && op != OP_MINUS && op != STAR && op != OP_DIV)
      fail(b->tok, "this operator is not defined for float_16t / float_24t (only + - * / and the comparisons)");
    Type* t = floatType(b->l.get(), b->r.get());
    b->l = floatConvert(b->l, t, b->tok);
    b->r = floatConvert(b->r, t, b->tok);
    b->opTy = t;
    b->ty = cmp ? Types::U8() : t;
    if (b->l->fconst && b->r->fconst) {
      double x = b->l->fv, y = b->r->fv, v = 0;
      bool typed = b->l->typedConst || b->r->typedConst;
      switch (op) {
        case OP_PLUS: v = x + y; break;
        case OP_MINUS: v = x - y; break;
        case STAR: v = x * y; break;
        case OP_DIV: v = x / y; break;
        case OP_EQUAL: v = x == y; break;
        case OP_NOT_EQUAL: v = x != y; break;
        case OP_LESS: v = x < y; break;
        case OP_LESS_OR_EQUAL: v = x <= y; break;
        case OP_MORE: v = x > y; break;
        default: v = x >= y; break;
      }
      if (cmp) { if (std::isnan(x) || std::isnan(y)) return; b->isConst = true; b->cv = (int32_t)v; b->typedConst = false; }
      else setFConst(b, t, v, typed);
    }
  }

  void floatUnary(expr_t& slot, Expr::Unary* u) {
    Type* t = u->e->ty;
    if (u->op == OP_NOT) {
      u->ty = Types::U8();
      if (u->e->fconst) { u->isConst = true; u->cv = u->e->fv == 0; }
      return;
    }
    if (u->op != OP_MINUS && u->op != OP_PLUS) fail(u->tok, "this operator is not defined for " + Types::str(t));
    u->ty = t;
    if (u->e->fconst) setFConst(u, t, u->op == OP_MINUS ? -u->e->fv : u->e->fv, u->e->typedConst);
    (void)slot;
  }

  // ------------------------------------------------------------------ conversions
  expr_t castTo(expr_t e, Type* t) {
    auto c = std::make_shared<Expr::Cast>(t, e);
    c->tok = e->tok;
    c->ty = t;
    c->lval = false;
    if (e->isConst && t->isScalar()) { c->isConst = true; c->cv = truncTo(e->cv, t); }
    return c;
  }

  // natural width arithmetic that can be redone in a wider type without changing meaning
  static bool retypable(Expression* e) {
    if (e->isConst) return false;
    if (auto* b = dynamic_cast<Expr::Binary*>(e)) {
      switch (b->op) {
        case OP_PLUS: case OP_MINUS: case STAR: case AMPERSAND: case BIT_OR: case BIT_XOR: case BIT_LEFT_SHIFT:
          return b->ty && b->ty->isInt();
        default: return false;
      }
    }
    if (auto* u = dynamic_cast<Expr::Unary*>(e)) return (u->op == OP_MINUS || u->op == BIT_NOT) && u->ty->isInt();
    if (auto* g = dynamic_cast<Expr::Group*>(e)) return retypable(g->e.get());
    if (auto* t = dynamic_cast<Expr::Ternary*>(e)) return t->ty->isInt();
    return false;
  }

  void widenSlot(expr_t& c, Type* t) {
    if (c->ty->width() < t->width() && retypable(c.get())) retype(c, t);
    else if (!Types::same(c->ty, t)) c = castTo(c, t);
  }

  void retype(expr_t& e, Type* t) {
    if (auto* b = dynamic_cast<Expr::Binary*>(e.get())) {
      widenSlot(b->l, t);
      if (b->op != BIT_LEFT_SHIFT) widenSlot(b->r, t);
      b->ty = b->opTy = t;
    } else if (auto* u = dynamic_cast<Expr::Unary*>(e.get())) {
      widenSlot(u->e, t);
      u->ty = t;
    } else if (auto* g = dynamic_cast<Expr::Group*>(e.get())) {
      widenSlot(g->e, t);
      g->ty = t;
    } else if (auto* tn = dynamic_cast<Expr::Ternary*>(e.get())) {
      widenSlot(tn->a, t); widenSlot(tn->b, t);
      tn->ty = t;
    }
  }

  // assignment-like conversion of `e` to type `to`
  void coerce(expr_t& e, Type* to, const token_t& where, const std::string& ctx) {
    value(e);
    Type* from = e->ty;
    if (to->isVoid()) return;
    if (to->isStruct() || from->isStruct()) {
      if (!Types::same(from, to)) fail(where, "cannot convert " + Types::str(from) + " to " + Types::str(to) + " in " + ctx);
      return;
    }
    if (from->isVoid()) fail(where, "void value used in " + ctx);
    if (!to->isScalar() || !from->isScalar()) fail(where, "cannot convert " + Types::str(from) + " to " + Types::str(to) + " in " + ctx);
    if (to->isFloat() || from->isFloat()) {
      if (to->isPtr() || from->isPtr()) fail(where, "cannot convert " + Types::str(from) + " to " + Types::str(to) + " in " + ctx);
      if (from->isFloat() && to->isInt() && !e->fconst) warn(where, Types::str(from) + " converted to " + Types::str(to) + " in " + ctx + " (truncated towards zero)");
      if (from->isFloat() && to->isFloat() && from->kind == Type::F24 && !e->fconst) { /* narrowing is the point of float_16t */ }
      e = floatConvert(e, to, where);
      return;
    }
    if (to->isPtr() && from->isPtr()) {
      Type *a = to->base, *b = from->base;
      bool ok = a->isVoid() || b->isVoid() || Types::same(a, b) || (a->size() == 1 && b->size() == 1 && a->isInt() && b->isInt());
      if (!ok) warn(where, "incompatible pointer types in " + ctx + ": " + Types::str(from) + " to " + Types::str(to));
      if (b->isConst && !a->isConst && !a->isVoid()) warn(where, "discards const qualifier in " + ctx);
      if (!Types::same(from, to)) e = castTo(e, to);
      return;
    }
    if (e->isConst) {
      if (!fits(e->cv, to) && !(to->isInt() && to->width() == 1 && e->cv >= -128 && e->cv <= 255) && !(to->width() == 2 && e->cv >= -32768 && e->cv <= 65535))
        warn(where, "constant " + std::to_string(e->cv) + " truncated to " + Types::str(to));
      if (!Types::same(from, to)) e = castTo(e, to);
      return;
    }
    if (to->isPtr() && from->isInt() && from->width() == 1) warn(where, "8 bit value converted to a pointer");
    if (from->isPtr() && to->isInt() && to->width() == 1) warn(where, "pointer truncated to 8 bit");
    if (Types::same(from, to)) return;
    if (from->isInt() && to->isInt() && from->width() < to->width() && retypable(e.get())) { retype(e, to); return; }
    e = castTo(e, to);
  }

  // expression used as a value: arrays decay, functions / void / struct rejected where needed
  Type* value(expr_t& e) {
    expr(e);
    if (e->ty->isArray()) {
      Type* p = Types::ptr(e->ty->base, e->ty->base->isConst, e->ty->base->isVolatile);
      auto c = std::make_shared<Expr::Cast>(p, e);
      c->tok = e->tok; c->ty = p;
      e = c;
    }
    return e->ty;
  }

  // ------------------------------------------------------------------ expressions
  void expr(expr_t& e) {
    Expression* p = e.get();
    const bool lv = lvalueCtx; lvalueCtx = false;       // set by assignments / ++ for their direct operand only
    if (e->ty) return;                                  // already typed (shared sub trees)
    if (auto* x = dynamic_cast<Expr::Literal*>(p)) return literal(x);
    if (auto* x = dynamic_cast<Expr::Var*>(p)) return variable(x);
    if (auto* x = dynamic_cast<Expr::Group*>(p)) {
      expr(x->e);
      x->ty = x->e->ty; x->lval = x->e->lval; x->isConst = x->e->isConst; x->cv = x->e->cv; x->typedConst = x->e->typedConst; x->fconst = x->e->fconst; x->fv = x->e->fv;
      return;
    }
    if (auto* x = dynamic_cast<Expr::Unary*>(p)) return unary(e, x);
    if (auto* x = dynamic_cast<Expr::Suffix*>(p)) {
      lvalueCtx = true; expr(x->e); lvalueCtx = false;
      if (isBitField(x->e)) return bitIncDec(e, x->e, x->op == OP_INC, false, x->tok);
      return incdec(x->e, x, x->op);
    }
    if (auto* x = dynamic_cast<Expr::Binary*>(p)) return binary(x);
    if (auto* x = dynamic_cast<Expr::Assign*>(p)) {
      if (!x->rawBits) {
        lvalueCtx = true; expr(x->target); lvalueCtx = false;
        if (isBitField(x->target)) return bitAssign(e, x);
      }
      return assign(x);
    }
    if (auto* x = dynamic_cast<Expr::Ternary*>(p)) return ternary(x);
    if (auto* x = dynamic_cast<Expr::Comma*>(p)) {
      expr(x->l); dropBits(x->l); value(x->r);
      x->ty = x->r->ty;
      return;
    }
    if (auto* x = dynamic_cast<Expr::Cast*>(p)) return cast(x);
    if (auto* x = dynamic_cast<Expr::Sizeof*>(p)) {
      Type* t = x->of;
      if (!t) { expr(x->e); t = x->e->ty; }
      if (t->isVoid() || t->isFunc()) fail(x->tok, "sizeof of " + Types::str(t));
      x->ty = Types::U16(); x->isConst = true; x->cv = (int32_t)t->size();
      if (x->cv < 256) x->ty = Types::U8();
      return;
    }
    if (auto* x = dynamic_cast<Expr::Index*>(p)) return index(x);
    if (auto* x = dynamic_cast<Expr::Field*>(p)) {
      field(x);
      if (x->member->bitWidth && !lv) { expr_t fe = e; e = bitRead(fe); }
      return;
    }
    if (auto* x = dynamic_cast<Expr::Invoke*>(p)) { if (tryInline(e, x)) return; return invoke(x); }
    if (dynamic_cast<Expr::Array*>(p)) fail(e->tok, "initializer list is not an expression");
    fail(e->tok, "unsupported expression");
  }

  void literal(Expr::Literal* l) {
    if (l->kind == Expr::Literal::FLT) {
      Type* t = l->fsuffix == 'h' ? Types::F16() : Types::F24();
      if (std::isinf(l->fvalue)) fail(l->tok, "float constant is too large");
      setFConst(l, t, l->fvalue, l->fsuffix != 0);
      return;
    }
    if (l->kind == Expr::Literal::STR) {
      l->label = strLabel(l->bytes);
      l->ty = Types::array(Types::constOf(Types::U8()), (uint32_t)l->bytes.size() + 1);
      return;
    }
    if (l->value < -32768 || l->value > 65535) fail(l->tok, "constant " + std::to_string(l->value) + " does not fit 16 bits");
    l->isConst = true; l->cv = l->value;
    l->ty = valueType(l->value);
    if (l->forceUnsigned && l->ty->kind == Type::I16) l->ty = Types::U16();
  }

  void variable(Expr::Var* v) {
    Symbol* s = v->globalOnly ? findGlobal(v->name) : lookup(v->name);
    if (!s) fail(v->tok, notVisible(v->name, "undeclared identifier '" + v->name + "'"));
    if (s->kind == Symbol::FUNC) {                       // a function name used as a value is its address
      const auto& bd = s->fn->decl->bind;
      if (bd.bound && (!bd.in.empty() || !bd.out.empty() || s->fn->label[0] == '$' || s->fn->label.compare(0, 4, "RST ") == 0))
        fail(v->tok, "'" + v->name + "' uses its own register convention, a pointer to it would call it the wrong way");
      noteRef(s->fn); s->used = true;
      v->sym = s; v->ty = Types::ptr(s->type); v->lval = false;
      return;
    }
    s->used = true;
    v->sym = s;
    v->ty = s->type;
    v->lval = !s->type->isArray() || true;
  }

  Type* promote2(expr_t& l, expr_t& r, bool isCompare) {
    Type *a = l->ty, *b = r->ty;
    Type* t;
    if (l->isConst && !l->typedConst && (!r->isConst || r->typedConst)) t = adopt(b, l->cv);
    else if (r->isConst && !r->typedConst && (!l->isConst || l->typedConst)) t = adopt(a, r->cv);
    else if (a->width() == b->width()) {
      if (a->isSigned() == b->isSigned()) t = a;
      else if (a->width() == 1) t = Types::I16();
      else t = Types::U16();
      if (a->isPtr()) t = Types::U16();
    } else t = a->width() > b->width() ? a : b;
    if (t->isPtr()) t = Types::U16();
    (void)isCompare;
    widenSlot(l, t);
    widenSlot(r, t);
    return t;
  }

  static Type* adopt(Type* other, int32_t cv) {
    if (other->isPtr()) return Types::U16();
    if (fits(cv, other)) return other;
    if (other->width() == 1) return cv > 32767 ? Types::U16() : Types::I16();
    return other;
  }

  expr_t scaled(expr_t idx, uint32_t size) {
    // index * element size as a 16 bit value
    Type* t = idx->ty->isSigned() ? Types::I16() : Types::U16();
    if (idx->isConst) {
      auto lit = std::make_shared<Expr::Literal>(Expr::Literal::NUM, (int32_t)((int64_t)idx->cv * size));
      lit->tok = idx->tok; lit->isConst = true; lit->cv = lit->value; lit->ty = Types::U16();
      if (lit->cv > 65535 || lit->cv < -32768) lit->cv &= 0xFFFF, lit->value = lit->cv;
      if (lit->cv < 0) lit->ty = Types::I16();
      return lit;
    }
    expr_t e = idx->ty->width() == 2 ? idx : castTo(idx, t);
    if (size == 1) return e;
    auto lit = std::make_shared<Expr::Literal>(Expr::Literal::NUM, (int32_t)size);
    lit->tok = idx->tok; lit->isConst = true; lit->cv = size; lit->ty = size < 256 ? Types::U8() : Types::U16();
    auto m = std::make_shared<Expr::Binary>(STAR, e, castTo(lit, t));
    m->tok = idx->tok; m->ty = m->opTy = t;
    return m;
  }

  void binary(Expr::Binary* b) {
    TokenT op = b->op;
    value(b->l);
    value(b->r);
    Type *lt = b->l->ty, *rt = b->r->ty;
    if (!lt->isScalar() || !rt->isScalar()) fail(b->tok, "invalid operands to binary operator: " + Types::str(lt) + " and " + Types::str(rt));

    if (op == OP_AND || op == OP_OR) {
      b->ty = Types::U8(); b->opTy = Types::U8();
      if (b->l->isConst && b->r->isConst) { b->isConst = true; b->cv = op == OP_AND ? (b->l->cv && b->r->cv) : (b->l->cv || b->r->cv); }
      return;
    }

    bool cmp = op == OP_EQUAL || op == OP_NOT_EQUAL || op == OP_LESS || op == OP_LESS_OR_EQUAL || op == OP_MORE || op == OP_MORE_OR_EQUAL;
    bool shift = op == BIT_LEFT_SHIFT || op == BIT_RIGHT_SHIFT;
    if (lt->isFloat() || rt->isFloat()) { floatBinary(b); return; }

    // pointer arithmetic
    if ((lt->isPtr() || rt->isPtr()) && !cmp) {
      if (op == OP_PLUS && lt->isPtr() && rt->isInt()) { ptrAdd(b, b->l, b->r, lt); return; }
      if (op == OP_PLUS && rt->isPtr() && lt->isInt()) { std::swap(b->l, b->r); ptrAdd(b, b->l, b->r, rt); return; }
      if (op == OP_MINUS && lt->isPtr() && rt->isInt()) { ptrAdd(b, b->l, b->r, lt); return; }
      if (op == OP_MINUS && lt->isPtr() && rt->isPtr()) {
        if (!Types::same(lt->base, rt->base)) fail(b->tok, "subtracting pointers of different types");
        uint32_t sz = lt->base->size();
        if (!sz) fail(b->tok, "pointer to void arithmetic");
        b->l = castTo(b->l, Types::U16()); b->r = castTo(b->r, Types::U16());
        b->ty = b->opTy = Types::U16();
        if (sz > 1) {
          auto lit = std::make_shared<Expr::Literal>(Expr::Literal::NUM, (int32_t)sz);
          lit->tok = b->tok; lit->isConst = true; lit->cv = sz; lit->ty = Types::U8();
          auto d = std::make_shared<Expr::Binary>(OP_DIV, nullptr, castTo(lit, Types::I16()));
          d->tok = b->tok;
          // wrap: (l - r) / size  -> build the division around this node by moving it into a copy
          auto inner = std::make_shared<Expr::Binary>(OP_MINUS, b->l, b->r);
          inner->tok = b->tok; inner->ty = inner->opTy = Types::I16();
          inner->l = castTo(inner->l, Types::I16()); inner->r = castTo(inner->r, Types::I16());
          d->l = inner; d->ty = d->opTy = Types::I16();
          b->op = OP_PLUS;                       // degenerate: (d) + 0
          b->l = d;
          auto zero = std::make_shared<Expr::Literal>(Expr::Literal::NUM, 0);
          zero->tok = b->tok; zero->isConst = true; zero->cv = 0; zero->ty = Types::I16();
          b->r = zero;
          b->ty = b->opTy = Types::I16();
        } else b->ty = Types::I16();
        return;
      }
      fail(b->tok, "invalid pointer arithmetic");
    }
    if (cmp && (lt->isPtr() || rt->isPtr())) {
      if (lt->isPtr() && rt->isPtr() && !Types::same(lt->base, rt->base) && !lt->base->isVoid() && !rt->base->isVoid())
        warn(b->tok, "comparison of distinct pointer types");
      Type* t = Types::U16();
      b->l = lt->width() == 2 ? b->l : castTo(b->l, t);
      b->r = rt->width() == 2 ? b->r : castTo(b->r, t);
      b->opTy = t; b->ty = Types::U8();
      return;
    }

    if (shift) {
      Type* t = lt;
      b->ty = b->opTy = t;
      // the count is a small unsigned value
      if (b->r->isConst) {
        if (b->r->cv < 0) err(b->tok, "negative shift count");
        if (b->r->cv >= (int)t->width() * 8) warn(b->tok, "shift count " + std::to_string(b->r->cv) + " is not smaller than the width of " + Types::str(t));
      } else if (rt->width() != 1 || rt->isSigned()) b->r = castTo(b->r, Types::U8());
    } else {
      Type* t = promote2(b->l, b->r, cmp);
      b->opTy = t;
      b->ty = cmp ? Types::U8() : t;
    }

    if (b->l->isConst && b->r->isConst) fold(b);
  }

  void ptrAdd(Expr::Binary* b, expr_t& p, expr_t& i, Type* pt) {
    uint32_t sz = pt->base->size();
    if (!sz) fail(b->tok, "arithmetic on a pointer to void/function");
    i = scaled(i, sz);
    b->ty = pt;
    b->opTy = Types::U16();
    if (i->ty->width() != 2) i = castTo(i, Types::U16());
  }

  void fold(Expr::Binary* b) {
    int32_t x = b->l->cv, y = b->r->cv, v = 0;
    switch (b->op) {
      case OP_PLUS: v = x + y; break;
      case OP_MINUS: v = x - y; break;
      case STAR: v = x * y; break;
      case OP_DIV: case OP_MOD:
        if (y == 0) fail(b->tok, "division by zero");
        v = b->op == OP_DIV ? x / y : x % y; break;
      case AMPERSAND: v = x & y; break;
      case BIT_OR: v = x | y; break;
      case BIT_XOR: v = x ^ y; break;
      case BIT_LEFT_SHIFT: v = (y < 0 || y > 31) ? 0 : (int32_t)((uint32_t)x << y); break;
      case BIT_RIGHT_SHIFT: v = (y < 0 || y > 31) ? 0 : x >> y; break;
      case OP_EQUAL: v = x == y; break;
      case OP_NOT_EQUAL: v = x != y; break;
      case OP_LESS: v = x < y; break;
      case OP_LESS_OR_EQUAL: v = x <= y; break;
      case OP_MORE: v = x > y; break;
      case OP_MORE_OR_EQUAL: v = x >= y; break;
      default: return;
    }
    b->isConst = true;
    b->cv = v;
    b->typedConst = b->l->typedConst || b->r->typedConst;
    if (b->typedConst && !(b->op >= OP_EQUAL && b->op <= OP_NOT_EQUAL) && b->ty->isInt()) { b->cv = truncTo(v, b->ty); return; }
    if (b->ty->kind != Type::U8 || v < 0 || v > 255) {
      if (v >= -32768 && v <= 65535) b->ty = (b->op >= OP_EQUAL && b->op <= OP_NOT_EQUAL) ? b->ty : (fits(v, b->ty) ? b->ty : valueType(v));
      else { b->cv = truncTo(v, Types::U16()); warn(b->tok, "constant expression overflows 16 bits"); b->ty = Types::U16(); }
    }
  }

  void unary(expr_t& slot, Expr::Unary* u) {
    switch (u->op) {
      case AMPERSAND: {
        expr(u->e);
        if (u->e->ty->isPtr() && u->e->ty->base->isFunc()) {       // &function == function
          if (auto* fv = dynamic_cast<Expr::Var*>(u->e.get())) if (fv->sym && fv->sym->kind == Symbol::FUNC) { slot = u->e; return; }
        }
        if (u->e->ty->isArray()) { u->ty = Types::ptr(u->e->ty->base, u->e->ty->base->isConst, u->e->ty->base->isVolatile); return; }
        if (!u->e->lval) fail(u->tok, "cannot take the address of this expression");
        if (auto* rv = dynamic_cast<Expr::Var*>(u->e.get())) if (rv->sym && !rv->sym->reg.empty()) fail(u->tok, "cannot take the address of '" + rv->name + "': it lives in register " + rv->sym->reg);
        if (auto* v = dynamic_cast<Expr::Var*>(u->e.get())) if (v->sym->hasAddr || v->sym->kind == Symbol::PARAM) {}
        u->ty = Types::ptr(u->e->ty, u->e->ty->kind != Type::PTR && u->e->ty->isConst, u->e->ty->kind != Type::PTR && u->e->ty->isVolatile);
        return;
      }
      case STAR: {
        value(u->e);
        if (!u->e->ty->isPtr()) fail(u->tok, "cannot dereference " + Types::str(u->e->ty));
        if (u->e->ty->base->isVoid()) fail(u->tok, "dereferencing a void pointer");
        if (u->e->ty->base->isFunc()) { slot = u->e; return; }       // *fp == fp
        u->ty = u->e->ty->base;
        u->lval = true;
        return;
      }
      case OP_INC: case OP_DEC:
        lvalueCtx = true; expr(u->e); lvalueCtx = false;
        if (isBitField(u->e)) return bitIncDec(slot, u->e, u->op == OP_INC, true, u->tok);
        return incdec(u->e, u, u->op);
      default: break;
    }
    value(u->e);
    Type* t = u->e->ty;
    if (!t->isScalar()) fail(u->tok, "invalid operand to unary operator: " + Types::str(t));
    if (t->isFloat()) { floatUnary(slot, u); return; }
    if (u->op == OP_NOT) {
      u->ty = Types::U8();
      if (u->e->isConst) { u->isConst = true; u->cv = !u->e->cv; }
      return;
    }
    if (t->isPtr()) fail(u->tok, "invalid operand to unary operator: " + Types::str(t));
    u->ty = t;
    if (u->e->isConst) {
      u->isConst = true;
      int32_t v = u->e->cv;
      u->cv = u->op == OP_MINUS ? -v : u->op == BIT_NOT ? ~v : v;
      u->typedConst = u->e->typedConst;
      if (u->typedConst) { u->cv = truncTo(u->cv, t); return; }
      if (u->op == BIT_NOT && t->kind == Type::U8) u->cv &= 0xFF, u->ty = Types::U8();
      else if (u->op == BIT_NOT && t->width() == 2) u->cv = truncTo(u->cv, t);
      else u->ty = valueType(u->cv);
    }
  }

  // ------------------------------------------------------------------ bit-fields
  // A bit-field is a Field node that names its storage unit (`member->type` at `member->offset`) plus bitOff / bitWidth.  Used as a value it
  // is rewritten into shifts and masks of the unit; stored to (=, op=, ++, --) it becomes a read-modify-write of the unit.  The unit is
  // reached through the same lvalue several times, so that lvalue must not contain a call or ++ / --.
  bool lvalueCtx = false;

  static bool isBitField(const expr_t& e) {
    auto* f = dynamic_cast<Expr::Field*>(e.get());
    return f && f->member && f->member->bitWidth;
  }
  static Type* unsignedOf(Type* t) { return t->width() == 1 ? Types::U8() : Types::U16(); }
  expr_t bfCast(Type* t, expr_t e, const token_t& tok) { auto c = std::make_shared<Expr::Cast>(t, e); c->tok = tok; return c; }
  expr_t bfBin(TokenT op, expr_t l, expr_t r, const token_t& tok) { auto b = std::make_shared<Expr::Binary>(op, l, r); b->tok = tok; return b; }

  // any integer value, made into what a bit-field of type T and width w holds (masked, sign extended for a signed one)
  expr_t bitFit(expr_t v, Type* T, int w, const token_t& tok) {
    const int bits = (int)T->size() * 8;
    Type* UT = unsignedOf(T);
    if (!T->isSigned()) {
      if (w == bits) return bfCast(T, v, tok);
      return bfCast(T, bfBin(AMPERSAND, bfCast(UT, v, tok), numLit((1 << w) - 1, tok), tok), tok);
    }
    const int k = bits - w;
    if (!k) return bfCast(T, v, tok);
    auto left = bfCast(T, bfBin(BIT_LEFT_SHIFT, bfCast(UT, v, tok), numLit(k, tok), tok), tok);
    return bfCast(T, bfBin(BIT_RIGHT_SHIFT, left, numLit(k, tok), tok), tok);
  }

  expr_t bitRead(expr_t fe) {
    auto* f = static_cast<Expr::Field*>(fe.get());
    const Member* m = f->member;
    Type* T = Types::unqualified(m->type);
    expr_t u = bfCast(unsignedOf(T), fe, f->tok);
    if (m->bitOff) u = bfBin(BIT_RIGHT_SHIFT, u, numLit(m->bitOff, f->tok), f->tok);
    // the top field of a unit: the shift already left zeros above it
    expr_t r = (!T->isSigned() && m->bitOff + m->bitWidth == (int)T->size() * 8) ? bfCast(T, u, f->tok) : bitFit(u, T, m->bitWidth, f->tok);
    expr(r);
    return r;
  }

  // the store `unit = unit with the field replaced by val`; `val` is any integer expression
  expr_t bitStore(Expr::Field* f, expr_t fe, expr_t val) {
    const Member* m = f->member;
    const token_t& tok = f->tok;
    Type* T = Types::unqualified(m->type);
    Type* UT = unsignedOf(T);
    const int bits = (int)T->size() * 8, w = m->bitWidth, off = m->bitOff;
    expr_t nv;
    if (w == bits) nv = bfCast(T, val, tok);
    else {
      const uint32_t mask = (1u << w) - 1, unit = bits == 16 ? 0xFFFFu : 0xFFu;
      expr_t put = bfBin(AMPERSAND, bfCast(UT, val, tok), numLit((int32_t)mask, tok), tok);
      if (off) put = bfBin(BIT_LEFT_SHIFT, put, numLit(off, tok), tok);
      expr_t keep = bfBin(AMPERSAND, bfCast(UT, fe, tok), numLit((int32_t)(unit & ~(mask << off)), tok), tok);
      nv = bfCast(T, bfBin(BIT_OR, keep, put, tok), tok);
    }
    auto a = std::make_shared<Expr::Assign>(ASSIGN, fe, nv);
    a->tok = tok; a->rawBits = true;
    return a;
  }

  Expr::Field* bitTarget(expr_t& target, const token_t& tok, expr_t& fe) {
    auto* f = static_cast<Expr::Field*>(target.get());
    if (Clone::hasEffects(f->base)) fail(tok, "the bit-field '" + f->name + "' is reached through a call or ++ / --, which would run several times: use a plain lvalue");
    if (Types::readOnly(f->ty)) fail(tok, "assignment of read-only object");
    fe = target;
    return f;
  }

  void bitAssign(expr_t& e, Expr::Assign* a) {
    expr_t fe;
    Expr::Field* f = bitTarget(a->target, a->tok, fe);
    expr_t val = a->value;
    if (a->op != ASSIGN) {
      TokenT op;
      switch (a->op) {
        case ASSIGN_PLUS: op = OP_PLUS; break;      case ASSIGN_MINUS: op = OP_MINUS; break;
        case ASSIGN_MUL: op = STAR; break;          case ASSIGN_DIV: op = OP_DIV; break;
        case ASSIGN_MOD: op = OP_MOD; break;        case ASSIGN_BIT_OR: op = BIT_OR; break;
        case ASSIGN_BIT_AND: op = AMPERSAND; break; case ASSIGN_BIT_XOR: op = BIT_XOR; break;
        case ASSIGN_SHL: op = BIT_LEFT_SHIFT; break; default: op = BIT_RIGHT_SHIFT; break;
      }
      val = bfBin(op, bitRead(fe), val, a->tok);
    }
    auto c = std::make_shared<Expr::Comma>(bitStore(f, fe, val), expr_t());
    c->tok = a->tok; c->bf = true;
    c->r = bitRead(fe);
    e = c;
    expr(e);
  }

  void bitIncDec(expr_t& slot, expr_t& target, bool inc, bool prefix, const token_t& tok) {
    expr_t fe;
    Expr::Field* f = bitTarget(target, tok, fe);
    const Member* m = f->member;
    auto st = bitStore(f, fe, bfBin(inc ? OP_PLUS : OP_MINUS, bitRead(fe), numLit(1, tok), tok));
    expr_t after = bitRead(fe);
    if (!prefix) after = bitFit(bfBin(inc ? OP_MINUS : OP_PLUS, after, numLit(1, tok), tok), Types::unqualified(m->type), m->bitWidth, tok);
    auto c = std::make_shared<Expr::Comma>(st, after);
    c->tok = tok; c->bf = true;
    slot = c;
    expr(slot);
  }

  // a statement does not need the value of a bit-field store
  static void dropBits(expr_t& e) {
    if (auto* c = dynamic_cast<Expr::Comma*>(e.get())) if (c->bf) { expr_t l = c->l; e = l; }
  }

  void incdec(expr_t& target, Expression* node, TokenT op) {
    (void)op;
    expr(target);
    if (!target->lval) fail(node->tok, "operand of ++/-- must be a variable");
    if (Types::readOnly(target->ty)) fail(node->tok, "cannot modify a const object");
    if (!target->ty->isScalar()) fail(node->tok, "invalid operand to ++/--");
    if (target->ty->isFloat()) fail(node->tok, "++ / -- is not defined for " + Types::str(target->ty) + ", write x += 1");
    node->ty = target->ty;
  }

  void assign(Expr::Assign* a) {
    expr(a->target);
    if (!a->target->lval) fail(a->tok, "left side of assignment is not a variable");
    if (a->target->ty->isArray()) fail(a->tok, "cannot assign to an array");
    if (!a->isInit && Types::readOnly(a->target->ty)) fail(a->tok, "assignment of read-only object");
    Type* tt = a->target->ty;
    a->ty = tt;
    if (a->op == ASSIGN) {
      if (tt->isStruct()) {
        expr(a->value);
        if (!Types::same(tt, a->value->ty) || !a->value->lval) fail(a->tok, "struct assignment needs a struct of the same type");
        return;
      }
      coerce(a->value, tt, a->tok, "assignment");
      return;
    }
    // compound
    value(a->value);
    if (!tt->isScalar() || !a->value->ty->isScalar()) fail(a->tok, "invalid operands to compound assignment");
    if (tt->isPtr()) {
      if ((a->op != ASSIGN_PLUS && a->op != ASSIGN_MINUS) || !a->value->ty->isInt()) fail(a->tok, "invalid pointer compound assignment");
      uint32_t sz = tt->base->size();
      if (!sz) fail(a->tok, "arithmetic on a pointer to void");
      a->value = scaled(a->value, sz);
      a->opTy = Types::U16();
      return;
    }
    if (a->value->ty->isPtr()) fail(a->tok, "invalid operands to compound assignment");
    if (tt->isFloat() || a->value->ty->isFloat()) {
      if (a->op != ASSIGN_PLUS && a->op != ASSIGN_MINUS && a->op != ASSIGN_MUL && a->op != ASSIGN_DIV)
        fail(a->tok, "this operator is not defined for float_16t / float_24t (only + - * /)");
      Type* t = tt->isFloat() && a->value->ty->isFloat() ? floatType(a->target.get(), a->value.get()) : (tt->isFloat() ? tt : a->value->ty);
      if (tt->isFloat() && a->value->fconst && !a->value->typedConst) t = tt;
      a->value = floatConvert(a->value, t, a->tok);
      a->opTy = t;
      return;
    }
    bool shift = a->op == ASSIGN_SHL || a->op == ASSIGN_SHR;
    if (shift) {
      a->opTy = tt;
      if (!a->value->isConst && (a->value->ty->width() != 1 || a->value->ty->isSigned())) a->value = castTo(a->value, Types::U8());
      return;
    }
    // the operation is done in the wider of both types, the result is truncated into the target
    expr_t dummy = a->target;                       // typing only, the target node must stay untouched
    Type* t;
    if (a->value->isConst) t = adopt(tt, a->value->cv);
    else if (tt->width() == a->value->ty->width()) {
      t = (tt->isSigned() == a->value->ty->isSigned()) ? tt : (tt->width() == 1 ? Types::I16() : Types::U16());
    } else t = tt->width() > a->value->ty->width() ? tt : a->value->ty;
    widenSlot(a->value, t);
    a->opTy = t;
  }

  void ternary(Expr::Ternary* t) {
    cond(t->cond);
    value(t->a); value(t->b);
    Type *x = t->a->ty, *y = t->b->ty;
    if (x->isVoid() && y->isVoid()) { t->ty = x; return; }
    if (x->isPtr() || y->isPtr()) {
      Type* p = x->isPtr() ? x : y;
      coerce(t->a, p, t->tok, "?:"); coerce(t->b, p, t->tok, "?:");
      t->ty = p;
      return;
    }
    if (x->isFloat() || y->isFloat()) {
      Type* ft = floatType(t->a.get(), t->b.get());
      t->a = floatConvert(t->a, ft, t->tok); t->b = floatConvert(t->b, ft, t->tok);
      t->ty = ft;
      return;
    }
    if (!x->isInt() || !y->isInt()) fail(t->tok, "?: arms have incompatible types " + Types::str(x) + " and " + Types::str(y));
    t->ty = promote2(t->a, t->b, false);
    if (t->cond->isConst && t->a->isConst && t->b->isConst) { t->isConst = true; t->cv = t->cond->cv ? t->a->cv : t->b->cv; }
  }

  void cast(Expr::Cast* c) {
    Type* to = c->to;
    value(c->e);
    Type* from = c->e->ty;
    c->ty = to;
    if (to->isVoid()) return;
    if (!to->isScalar() || !from->isScalar()) fail(c->tok, "cannot cast " + Types::str(from) + " to " + Types::str(to));
    if (to->isFloat() || from->isFloat()) {
      if (to->isPtr() || from->isPtr()) fail(c->tok, "cannot cast " + Types::str(from) + " to " + Types::str(to));
      double v;
      if (to->isFloat() && constValue(c->e.get(), v)) { setFConst(c, to, v, true); return; }
      if (to->isInt() && c->e->fconst) {
        expr_t k = floatConvert(c->e, to, c->tok);
        c->isConst = true; c->cv = k->cv; c->typedConst = true;
      }
      return;
    }
    if (c->e->isConst) { c->isConst = true; c->typedConst = true; c->cv = truncTo(c->e->cv, to); return; }
    if (from->isInt() && to->isInt() && from->width() < to->width() && retypable(c->e.get())) retype(c->e, to);
  }

  void index(Expr::Index* x) {
    value(x->base);
    value(x->index);
    Type* bt = x->base->ty;
    if (!bt->isPtr() && x->index->ty->isPtr()) { std::swap(x->base, x->index); bt = x->base->ty; }
    if (!bt->isPtr()) fail(x->tok, "subscripted value is neither array nor pointer: " + Types::str(bt));
    if (!x->index->ty->isInt()) fail(x->tok, "array index is not an integer");
    if (bt->base->isVoid()) fail(x->tok, "subscript of a void pointer");
    uint32_t sz = bt->base->size();
    x->index = scaled(x->index, sz);
    x->ty = bt->base;
    x->lval = true;
    // bounds check of constant indices on real arrays
    if (auto* c = dynamic_cast<Expr::Cast*>(x->base.get())) {
      if (c->e->ty->isArray() && x->index->isConst && sz && (uint32_t)x->index->cv / sz >= c->e->ty->count && c->e->ty->count)
        warn(x->tok, "array index " + std::to_string(x->index->cv / (int)sz) + " is out of bounds (size " + std::to_string(c->e->ty->count) + ")");
    }
  }

  void field(Expr::Field* f) {
    Type* st;
    if (f->arrow) {
      value(f->base);
      if (!f->base->ty->isPtr() || !f->base->ty->base->isStruct()) fail(f->tok, "'->' needs a pointer to a struct, not " + Types::str(f->base->ty));
      st = f->base->ty->base;
      f->lval = true;
    } else {
      expr(f->base);
      if (!f->base->ty->isStruct()) fail(f->tok, "'.' needs a struct, not " + Types::str(f->base->ty) + " (use '->' for pointers)");
      st = f->base->ty;
      f->lval = f->base->lval;
    }
    if (!st->sdef->complete) fail(f->tok, "struct " + st->sdef->tag + " is incomplete");
    const Member* m = st->sdef->find(f->name);
    while (!m) {                                            // a member of an unnamed struct / union: go through it
      const Member* am = Types::viaAnon(st->sdef, f->name);
      if (!am) fail(f->tok, std::string(st->sdef->isUnion ? "union " : "struct ") + st->sdef->tag + " has no member '" + f->name + "'");
      auto inner = std::make_shared<Expr::Field>(f->base, am->name, f->arrow);
      inner->tok = f->tok; inner->member = am; inner->lval = f->lval;
      Type* it = am->type;
      if (st->isConst && !it->isConst) it = Types::constOf(it);
      if (st->isVolatile && !it->isVolatile) it = Types::volatileOf(it);
      inner->ty = it;
      f->base = inner; f->arrow = false; st = it;
      m = st->sdef->find(f->name);
    }
    f->member = m;
    f->ty = m->type;
    if (st->isConst && !m->type->isConst) f->ty = Types::constOf(m->type);
    if (st->isVolatile && !m->type->isVolatile) f->ty = Types::volatileOf(f->ty);
  }

  void invoke(Expr::Invoke* c) {
    Expression* ce = c->callee.get();
    while (auto* g = dynamic_cast<Expr::Group*>(ce)) ce = g->e.get();
    auto* v = dynamic_cast<Expr::Var*>(ce);
    Symbol* s = v ? (v->globalOnly ? findGlobal(v->name) : lookup(v->name)) : nullptr;
    if (!v || (s && s->kind != Symbol::FUNC)) {              // call through a pointer
      value(c->callee);
      Type* ft = c->callee->ty;
      if (!(ft->isPtr() && ft->base->isFunc())) fail(c->tok, "called object is not a function (" + Types::str(ft) + ")");
      ft = ft->base;
      if (fn) fn->hasCalls = true;
      if (c->args.size() != ft->params.size())
        fail(c->tok, "call expects " + std::to_string(ft->params.size()) + " argument(s), got " + std::to_string(c->args.size()));
      if (ft->params.size() > 3) fail(c->tok, "more than 3 parameters");
      checkFloatSlots(ft->params, c->tok);
      for (size_t i = 0; i < c->args.size(); i++) coerce(c->args[i], ft->params[i], c->args[i]->tok ? c->args[i]->tok : c->tok, "argument " + std::to_string(i + 1));
      c->fnType = ft;
      c->ty = ft->base;
      return;
    }
    if (!s) fail(v->tok, notVisible(v->name, "call to undeclared function '" + v->name + "'"));
    FuncInfo* f = s->fn;
    noteRef(f);
    v->sym = s; v->ty = s->type;
    if (fn) fn->hasCalls = true;
    if (c->args.size() != f->type->params.size())
      fail(c->tok, "'" + v->name + "' expects " + std::to_string(f->type->params.size()) + " argument(s), got " + std::to_string(c->args.size()));
    for (size_t i = 0; i < c->args.size(); i++) coerce(c->args[i], f->type->params[i], c->args[i]->tok ? c->args[i]->tok : c->tok, "argument " + std::to_string(i + 1) + " of '" + v->name + "'");
    c->fn = f;
    c->ty = f->ret;
  }
};
};
