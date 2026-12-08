#pragma once
#include <functional>
#include "AST.h"

namespace Zazy {

/** Visits the nodes of untyped (or typed) trees: every expression below an expression / statement, and every statement below a statement. */
namespace Walk {

typedef std::function<void(Expression*)> ExprFn;
typedef std::function<void(Statement*)> StmtFn;

inline Expression* strip(Expression* e) {
  while (auto* g = dynamic_cast<Expr::Group*>(e)) e = g->e.get();
  return e;
}

inline void expr(const expr_t& e, const ExprFn& f) {
  Expression* p = e.get();
  if (!p) return;
  f(p);
  if (auto* x = dynamic_cast<Expr::Unary*>(p)) expr(x->e, f);
  else if (auto* x = dynamic_cast<Expr::Suffix*>(p)) expr(x->e, f);
  else if (auto* x = dynamic_cast<Expr::Binary*>(p)) { expr(x->l, f); expr(x->r, f); }
  else if (auto* x = dynamic_cast<Expr::Assign*>(p)) { expr(x->target, f); expr(x->value, f); }
  else if (auto* x = dynamic_cast<Expr::Ternary*>(p)) { expr(x->cond, f); expr(x->a, f); expr(x->b, f); }
  else if (auto* x = dynamic_cast<Expr::Comma*>(p)) { expr(x->l, f); expr(x->r, f); }
  else if (auto* x = dynamic_cast<Expr::Group*>(p)) expr(x->e, f);
  else if (auto* x = dynamic_cast<Expr::Cast*>(p)) expr(x->e, f);
  else if (auto* x = dynamic_cast<Expr::Sizeof*>(p)) expr(x->e, f);
  else if (auto* x = dynamic_cast<Expr::Index*>(p)) { expr(x->base, f); expr(x->index, f); }
  else if (auto* x = dynamic_cast<Expr::Field*>(p)) expr(x->base, f);
  else if (auto* x = dynamic_cast<Expr::Invoke*>(p)) { expr(x->callee, f); for (auto& a : x->args) expr(a, f); }
  else if (auto* x = dynamic_cast<Expr::Array*>(p)) { for (auto& a : x->elems) expr(a, f); }
}

inline void stmt(const stmt_t& s, const ExprFn& fe, const StmtFn& fs) {
  Statement* p = s.get();
  if (!p) return;
  if (fs) fs(p);
  if (auto* x = dynamic_cast<Stmt::Block*>(p)) { for (auto& c : x->body) stmt(c, fe, fs); }
  else if (auto* x = dynamic_cast<Stmt::ExprStmt*>(p)) expr(x->e, fe);
  else if (auto* x = dynamic_cast<Decl::Var*>(p)) { expr(x->init, fe); for (auto& c : x->initCode) stmt(c, fe, fs); }
  else if (auto* x = dynamic_cast<Stmt::If*>(p)) { expr(x->cond, fe); stmt(x->then, fe, fs); stmt(x->els, fe, fs); }
  else if (auto* x = dynamic_cast<Stmt::While*>(p)) { expr(x->cond, fe); stmt(x->body, fe, fs); }
  else if (auto* x = dynamic_cast<Stmt::Do*>(p)) { stmt(x->body, fe, fs); expr(x->cond, fe); }
  else if (auto* x = dynamic_cast<Stmt::For*>(p)) { stmt(x->init, fe, fs); expr(x->cond, fe); expr(x->step, fe); stmt(x->body, fe, fs); }
  else if (auto* x = dynamic_cast<Stmt::Return*>(p)) expr(x->value, fe);
  else if (auto* x = dynamic_cast<Stmt::Switch*>(p)) { expr(x->cond, fe); stmt(x->body, fe, fs); }
  else if (auto* x = dynamic_cast<Stmt::Case*>(p)) expr(x->value, fe);
}

}
}
