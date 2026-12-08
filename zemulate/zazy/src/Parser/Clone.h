#pragma once
#include <functional>
#include "AST.h"

namespace Zazy {

/**
 * Copies of untyped expression trees, for `inline` functions: the body of the function is copied when it is declared (before Semantic
 * changes the tree), and every call becomes a copy of that body with the parameters replaced by the arguments.
 */
namespace Clone {

typedef std::function<expr_t(const std::string&)> Subst;         // parameter name -> the expression that takes its place (null: not a parameter)

inline expr_t expr(const expr_t& e, const Subst& sub, bool globalOnly);

inline std::vector<expr_t> list(const std::vector<expr_t>& v, const Subst& sub, bool globalOnly) {
  std::vector<expr_t> r;
  for (auto& x : v) r.push_back(expr(x, sub, globalOnly));
  return r;
}

inline expr_t expr(const expr_t& e, const Subst& sub, bool globalOnly) {
  if (!e) return nullptr;
  Expression* p = e.get();
  expr_t r;
  if (auto* x = dynamic_cast<Expr::Literal*>(p)) {
    auto n = std::make_shared<Expr::Literal>(x->kind, x->value);
    n->bytes = x->bytes; n->forceUnsigned = x->forceUnsigned; n->fvalue = x->fvalue; n->fsuffix = x->fsuffix;
    r = n;
  } else if (auto* x = dynamic_cast<Expr::Var*>(p)) {
    if (sub) if (expr_t s = sub(x->name)) return s;
    auto n = std::make_shared<Expr::Var>(x->name);
    n->globalOnly = globalOnly;
    r = n;
  } else if (auto* x = dynamic_cast<Expr::Unary*>(p)) r = std::make_shared<Expr::Unary>(x->op, expr(x->e, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Suffix*>(p)) r = std::make_shared<Expr::Suffix>(x->op, expr(x->e, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Binary*>(p)) r = std::make_shared<Expr::Binary>(x->op, expr(x->l, sub, globalOnly), expr(x->r, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Assign*>(p)) { auto n = std::make_shared<Expr::Assign>(x->op, expr(x->target, sub, globalOnly), expr(x->value, sub, globalOnly)); n->isInit = x->isInit; r = n; }
  else if (auto* x = dynamic_cast<Expr::Ternary*>(p)) r = std::make_shared<Expr::Ternary>(expr(x->cond, sub, globalOnly), expr(x->a, sub, globalOnly), expr(x->b, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Comma*>(p)) r = std::make_shared<Expr::Comma>(expr(x->l, sub, globalOnly), expr(x->r, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Group*>(p)) r = std::make_shared<Expr::Group>(expr(x->e, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Cast*>(p)) r = std::make_shared<Expr::Cast>(x->to, expr(x->e, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Sizeof*>(p)) r = std::make_shared<Expr::Sizeof>(x->of, expr(x->e, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Index*>(p)) r = std::make_shared<Expr::Index>(expr(x->base, sub, globalOnly), expr(x->index, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Field*>(p)) r = std::make_shared<Expr::Field>(expr(x->base, sub, globalOnly), x->name, x->arrow);
  else if (auto* x = dynamic_cast<Expr::Invoke*>(p)) r = std::make_shared<Expr::Invoke>(expr(x->callee, sub, globalOnly), list(x->args, sub, globalOnly));
  else if (auto* x = dynamic_cast<Expr::Array*>(p)) r = std::make_shared<Expr::Array>(list(x->elems, sub, globalOnly));
  if (r) r->tok = e->tok;
  return r;                                                        // null for a node that is not known: the caller gives up
}

// does the tree contain anything that changes something (a call, an assignment, ++ / --)?  Reading a volatile is checked by the caller.
inline bool hasEffects(const expr_t& e) {
  Expression* p = e.get();
  if (!p) return false;
  if (dynamic_cast<Expr::Invoke*>(p) || dynamic_cast<Expr::Assign*>(p) || dynamic_cast<Expr::Suffix*>(p)) return true;
  if (auto* x = dynamic_cast<Expr::Unary*>(p)) return x->op == OP_INC || x->op == OP_DEC || hasEffects(x->e);
  if (auto* x = dynamic_cast<Expr::Binary*>(p)) return hasEffects(x->l) || hasEffects(x->r);
  if (auto* x = dynamic_cast<Expr::Ternary*>(p)) return hasEffects(x->cond) || hasEffects(x->a) || hasEffects(x->b);
  if (auto* x = dynamic_cast<Expr::Comma*>(p)) return hasEffects(x->l) || hasEffects(x->r);
  if (auto* x = dynamic_cast<Expr::Group*>(p)) return hasEffects(x->e);
  if (auto* x = dynamic_cast<Expr::Cast*>(p)) return hasEffects(x->e);
  if (auto* x = dynamic_cast<Expr::Index*>(p)) return hasEffects(x->base) || hasEffects(x->index);
  if (auto* x = dynamic_cast<Expr::Field*>(p)) return hasEffects(x->base);
  if (dynamic_cast<Expr::Array*>(p)) return true;
  return false;
}

// uses of the name `n` as a variable: how many, and is one of them in a part that is not always evaluated (right of && ||, a ?: branch)?
// `bad` is set when the name is modified or its address is taken (a parameter that is assigned cannot be replaced by an argument)
inline void uses(const expr_t& e, const std::string& n, int& count, bool& conditional, bool& bad, bool inCond = false) {
  Expression* p = e.get();
  if (!p) return;
  auto isName = [&](const expr_t& x) { Expression* q = x.get(); while (auto* g = dynamic_cast<Expr::Group*>(q)) q = g->e.get(); auto* v = dynamic_cast<Expr::Var*>(q); return v && v->name == n; };
  if (auto* x = dynamic_cast<Expr::Var*>(p)) { if (x->name == n) { count++; if (inCond) conditional = true; } return; }
  if (auto* x = dynamic_cast<Expr::Unary*>(p)) {
    if ((x->op == OP_INC || x->op == OP_DEC || x->op == AMPERSAND) && isName(x->e)) bad = true;
    uses(x->e, n, count, conditional, bad, inCond); return;
  }
  if (auto* x = dynamic_cast<Expr::Suffix*>(p)) { if (isName(x->e)) bad = true; uses(x->e, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Assign*>(p)) { if (isName(x->target)) bad = true; uses(x->target, n, count, conditional, bad, inCond); uses(x->value, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Binary*>(p)) {
    uses(x->l, n, count, conditional, bad, inCond);
    uses(x->r, n, count, conditional, bad, inCond || x->op == OP_AND || x->op == OP_OR);
    return;
  }
  if (auto* x = dynamic_cast<Expr::Ternary*>(p)) {
    uses(x->cond, n, count, conditional, bad, inCond); uses(x->a, n, count, conditional, bad, true); uses(x->b, n, count, conditional, bad, true); return;
  }
  if (auto* x = dynamic_cast<Expr::Comma*>(p)) { uses(x->l, n, count, conditional, bad, inCond); uses(x->r, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Group*>(p)) { uses(x->e, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Cast*>(p)) { uses(x->e, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Sizeof*>(p)) { uses(x->e, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Index*>(p)) { uses(x->base, n, count, conditional, bad, inCond); uses(x->index, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Field*>(p)) { uses(x->base, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Invoke*>(p)) { uses(x->callee, n, count, conditional, bad, inCond); for (auto& a : x->args) uses(a, n, count, conditional, bad, inCond); return; }
  if (auto* x = dynamic_cast<Expr::Array*>(p)) { for (auto& a : x->elems) uses(a, n, count, conditional, bad, inCond); return; }
}

// does the tree call the function `name` (direct recursion)?
inline bool calls(const expr_t& e, const std::string& name) {
  Expression* p = e.get();
  if (!p) return false;
  if (auto* x = dynamic_cast<Expr::Invoke*>(p)) {
    Expression* q = x->callee.get(); while (auto* g = dynamic_cast<Expr::Group*>(q)) q = g->e.get();
    if (auto* v = dynamic_cast<Expr::Var*>(q)) if (v->name == name) return true;
    for (auto& a : x->args) if (calls(a, name)) return true;
    return calls(x->callee, name);
  }
  if (auto* x = dynamic_cast<Expr::Unary*>(p)) return calls(x->e, name);
  if (auto* x = dynamic_cast<Expr::Suffix*>(p)) return calls(x->e, name);
  if (auto* x = dynamic_cast<Expr::Assign*>(p)) return calls(x->target, name) || calls(x->value, name);
  if (auto* x = dynamic_cast<Expr::Binary*>(p)) return calls(x->l, name) || calls(x->r, name);
  if (auto* x = dynamic_cast<Expr::Ternary*>(p)) return calls(x->cond, name) || calls(x->a, name) || calls(x->b, name);
  if (auto* x = dynamic_cast<Expr::Comma*>(p)) return calls(x->l, name) || calls(x->r, name);
  if (auto* x = dynamic_cast<Expr::Group*>(p)) return calls(x->e, name);
  if (auto* x = dynamic_cast<Expr::Cast*>(p)) return calls(x->e, name);
  if (auto* x = dynamic_cast<Expr::Index*>(p)) return calls(x->base, name) || calls(x->index, name);
  if (auto* x = dynamic_cast<Expr::Field*>(p)) return calls(x->base, name);
  return false;
}

}
}
