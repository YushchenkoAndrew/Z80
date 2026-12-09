#pragma once
#include <map>
#include "AST.h"
#include "../Lexer.h"

namespace Zazy {

/**
 * Recursive descent parser for the zazy C subset.
 *
 *   program     -> ( declaration | asm-block | ";" )* EOF
 *   declaration -> spec declarator ( "=" init )? ( "," declarator ... )* ";"
 *                | spec declarator "(" params ")" ( binding ";" | block )
 *
 * Types are resolved while parsing (typedef names have to be known to tell a cast from a
 * parenthesised expression, and struct layouts are needed for sizeof / array dimensions), enum
 * constants are folded into literals. Everything else (names, conversions, constness of
 * expressions) is Sema's job.
 */
class Parser {
  struct ParseError {};

  struct Spec {
    Type* type = nullptr;
    bool isStatic = false, isExtern = false, isTypedef = false, isNaked = false, isInterrupt = false, isUsedMark = false, isConst = false, isVolatile = false, isInline = false;
    bool defined = false;           // a struct / enum body was parsed as part of the spec
    stmt_t node;                    // Decl::Struct / Decl::Enum for the printer
  };

public:
  Parser(const std::string& src) {
    Lexer lexer(src);
    for (;;) {
      token_t t = lexer.next();
      toks.push_back(t);
      if (t->token == T_EOF) break;
    }
    for (auto& e : lexer.errors) {
      int l = 0, c = 0;
      if (sscanf(e.c_str(), "[Ln %d Col %d]", &l, &c) == 2) {
        auto p = e.find("Error: ");
        std::string msg = p == std::string::npos ? e : e.substr(p + 7);
        while (!msg.empty() && (msg.back() == '\n' || msg.back() == '.')) msg.pop_back();
        Diag::error(l, c, msg);
      } else Diag::plain(e);
    }
  }

  std::vector<stmt_t> parse() {
    std::vector<stmt_t> out;
    while (!check(T_EOF)) {
      try { top(out); }
      catch (ParseError&) { sync(); }
    }
    if (pendingUsed) Diag::error(pendingUsedTok->line, pendingUsedTok->col, "#pragma used must be followed by a function");
    return out;
  }

private:
  std::vector<token_t> toks;
  size_t pos = 0;
  int anon = 0;

  std::map<std::string, Type*> typedefs;
  std::map<std::string, StructDef*> structTags;
  std::map<std::string, int32_t> enumConsts;
  std::map<std::string, Type*> enumTags;

  // -------------------------------------------------------------------------- token helpers
  const token_t& cur() const { return toks[pos]; }
  const token_t& at(size_t n) const { return toks[std::min(pos + n, toks.size() - 1)]; }
  bool check(TokenT t) const { return cur()->token == t; }
  bool checkAt(size_t n, TokenT t) const { return at(n)->token == t; }
  token_t advance() { token_t t = cur(); if (t->token != T_EOF) pos++; return t; }
  bool match(TokenT t) { if (check(t)) { advance(); return true; } return false; }

  [[noreturn]] void fail(const token_t& t, const std::string& msg) {
    Diag::error(t->line, t->col, msg);
    throw ParseError();
  }

  token_t expect(TokenT t, const std::string& what) {
    if (!check(t)) fail(cur(), "expected " + what + (cur()->token == T_EOF ? " before end of file" : ", found '" + cur()->lexeme + "'"));
    return advance();
  }

  bool isIdent(const char* name) const { return check(IDENTIFIER) && cur()->lexeme == name; }

  void sync() {
    // skip to the end of the broken declaration / statement
    int depth = 0;
    while (!check(T_EOF)) {
      TokenT t = cur()->token;
      if (t == LEFT_CURLY_BRACE) depth++;
      if (t == RIGHT_CURLY_BRACE) { if (depth > 0) depth--; if (depth == 0) { advance(); return; } }
      if (t == SEMICOLON && depth == 0) { advance(); return; }
      advance();
    }
  }

  // -------------------------------------------------------------------------- types
  bool isTypeKeyword(TokenT t) const {
    switch (t) {
      case W_VOID: case W_UINT8: case W_INT8: case W_UINT16: case W_INT16: case W_FLOAT16: case W_FLOAT24:
      case W_CHAR: case W_SHORT: case W_INT: case W_STRUCT: case W_ENUM: case W_CONST: case W_VOLATILE: case W_UNION:
        return true;
      default: return false;
    }
  }
  bool isTypeStart(size_t n = 0) const {
    const token_t& t = at(n);
    if (isTypeKeyword(t->token)) return true;
    return t->token == IDENTIFIER && typedefs.count(t->lexeme);
  }
  bool isDeclStart() const {
    TokenT t = cur()->token;
    return isTypeStart() || t == W_STATIC || t == W_EXTERN || t == W_TYPEDEF || t == W_NAKED || t == W_INTERRUPT || t == W_INLINE || t == W_VOLATILE || t == W_AUTO;
  }

  // storage class + qualifiers + base type
  Spec spec() {
    Spec s;
    token_t first = cur();
    for (;;) {
      TokenT t = cur()->token;
      if (t == W_STATIC) { s.isStatic = true; advance(); }
      else if (t == W_EXTERN) { s.isExtern = true; advance(); }
      else if (t == W_TYPEDEF) { s.isTypedef = true; advance(); }
      else if (t == W_NAKED) { s.isNaked = true; advance(); }
      else if (t == W_INTERRUPT) { s.isInterrupt = true; advance(); }
      else if (t == W_INLINE) { s.isInline = true; advance(); }
      else if (t == W_VOLATILE) { s.isVolatile = true; advance(); }
      else if (t == W_AUTO) { advance(); }
      else if (t == W_CONST) { s.isConst = true; advance(); }
      else break;
    }
    if (s.type) return s;

    TokenT t = cur()->token;
    switch (t) {
      case W_VOID:   advance(); s.type = Types::Void(); break;
      case W_UINT8:
      case W_CHAR:   advance(); s.type = Types::U8(); break;
      case W_INT8:   advance(); s.type = Types::I8(); break;
      case W_FLOAT16: advance(); s.type = Types::F16(); break;
      case W_FLOAT24: advance(); s.type = Types::F24(); break;
      case W_UINT16: advance(); s.type = Types::U16(); break;
      case W_INT16:
      case W_INT:    advance(); s.type = Types::I16(); break;
      case W_SHORT:  advance(); match(W_INT); s.type = Types::I16(); break;
      case W_STRUCT:
      case W_UNION:  s.type = structSpec(s); break;
      case W_ENUM:   s.type = enumSpec(s); break;
      case IDENTIFIER: {
        auto it = typedefs.find(cur()->lexeme);
        if (it == typedefs.end()) fail(cur(), "unknown type name '" + cur()->lexeme + "'");
        advance();
        s.type = it->second;
        break;
      }
      default: fail(cur(), "expected a type, found '" + cur()->lexeme + "'");
    }
    // `uint8_t const x`
    while (check(W_CONST) || check(W_VOLATILE)) { if (check(W_CONST)) s.isConst = true; else s.isVolatile = true; advance(); }
    if (s.isConst) s.type = s.type->kind == Type::PTR ? Types::selfConstOf(s.type) : Types::constOf(s.type);       // `const P x` with a pointer typedef: the pointer is const
    if (s.isVolatile) s.type = Types::volatileOf(s.type);
    (void)first;
    return s;
  }

  Type* structSpec(Spec& s) {
    token_t kw = advance();
    const bool isUnion = kw->token == W_UNION;
    const std::string what = isUnion ? "union" : "struct";
    std::string tag;
    token_t tagTok = cur();
    if (check(IDENTIFIER)) tag = advance()->lexeme;

    StructDef* d = nullptr;
    if (!tag.empty()) {
      auto it = structTags.find(tag);
      if (it != structTags.end()) d = it->second;
    }
    bool body = check(LEFT_CURLY_BRACE);
    if (d && d->isUnion != isUnion) fail(tagTok, "'" + tag + "' is a " + (d->isUnion ? "union" : "struct") + ", not a " + what);
    if (!d) {
      if (tag.empty() && !body) fail(kw, what + " needs a tag or a body");
      d = Types::newStruct(tag.empty() ? "<anon" + std::to_string(anon++) + ">" : tag);
      d->isUnion = isUnion;
      if (!tag.empty()) structTags[tag] = d;
    }
    Type* ty = Types::structType(d);

    if (!body) return ty;
    advance();
    if (d->complete) fail(tagTok, "redefinition of " + what + " " + d->tag);

    uint32_t offset = 0, size = 0;
    uint32_t unitOff = 0, unitBytes = 0, unitUsed = 0;         // the storage unit bit-fields are being packed into
    while (!check(RIGHT_CURLY_BRACE) && !check(T_EOF)) {
      Spec ms = spec();
      if (ms.isStatic || ms.isExtern || ms.isTypedef) fail(cur(), "storage class not allowed in a " + what + " member");
      // `union { uint8_t a; uint16_t b; };` inside a struct: an unnamed member, its fields are used as if they were the parent's
      if (check(SEMICOLON) && ms.type->isStruct() && ms.type->sdef->tag[0] == '<') {
        Member am{"<anon-member" + std::to_string(anon++) + ">", ms.type, isUnion ? 0 : offset};
        am.anon = true;
        for (auto& pm : d->members) if (!pm.anon) for (auto& im : ms.type->sdef->members) if (!im.anon && pm.name == im.name) fail(cur(), "duplicate member '" + im.name + "'");
        d->members.push_back(am);
        unitBytes = 0;
        advance();
        if (isUnion) size = std::max(size, ms.type->size()); else offset += ms.type->size();
        continue;
      }
      do {
        std::string name; token_t nameTok = cur();
        Type* mt = check(COLON) ? ms.type : declarator(ms.type, name, nameTok, nullptr, false);      // `uint8_t : 3;` is padding
        if (match(COLON)) {                                                                        // bit-field: `uint8_t flag : 3;`
          if (!mt->isInt()) fail(nameTok, "bit-field '" + name + "' needs an integer type, not " + Types::str(mt));
          const int bits = (int)mt->size() * 8;
          int32_t w = constExpr();
          if (w < 0 || w > bits) fail(nameTok, "width " + std::to_string(w) + " of bit-field '" + name + "' does not fit " + Types::str(mt));
          if (w == 0) { if (!name.empty()) fail(nameTok, "bit-field '" + name + "' has zero width"); unitBytes = 0; continue; }
          uint32_t S = mt->size(), off, bo;
          if (isUnion) { off = 0; bo = 0; size = std::max(size, S); }
          else if (unitBytes == S && unitUsed + (uint32_t)w <= (uint32_t)bits) { off = unitOff; bo = unitUsed; unitUsed += (uint32_t)w; }
          else { unitOff = offset; unitBytes = S; unitUsed = (uint32_t)w; off = offset; bo = 0; offset += S; }
          if (!name.empty()) {
            if (d->find(name)) fail(nameTok, "duplicate member '" + name + "'");
            Member bm{name, mt, off};
            bm.bitWidth = (uint8_t)w; bm.bitOff = (uint8_t)bo;
            d->members.push_back(bm);
            d->hasBits = true;
          }
          continue;
        }
        unitBytes = 0;
        if (mt->isVoid()) fail(nameTok, "member '" + name + "' declared void");
        if (mt->isFunc()) fail(nameTok, "function members are not supported");
        if (mt->isStruct() && !mt->sdef->complete) fail(nameTok, "member '" + name + "' has incomplete type " + Types::str(mt));
        if (mt->isArray() && mt->count == 0) fail(nameTok, "member '" + name + "' needs an array size");
        if (d->find(name)) fail(nameTok, "duplicate member '" + name + "'");
        for (auto& pm : d->members) if (pm.anon && Types::hasMember(pm.type->sdef, name)) fail(nameTok, "duplicate member '" + name + "'");
        d->members.push_back({name, mt, isUnion ? 0 : offset});
        if (isUnion) size = std::max(size, mt->size()); else offset += mt->size();
      } while (match(COMMA));
      expect(SEMICOLON, "';' after " + what + " member");
    }
    expect(RIGHT_CURLY_BRACE, "'}'");
    if (d->members.empty()) fail(kw, "empty " + what);
    d->size = isUnion ? size : offset;
    d->complete = true;

    s.defined = true;
    auto node = std::make_shared<Decl::Struct>();
    node->tok = kw; node->type = ty;
    s.node = node;
    return ty;
  }

  Type* enumSpec(Spec& s) {
    token_t kw = advance();
    std::string tag;
    if (check(IDENTIFIER)) tag = advance()->lexeme;
    Type* ty = Types::I16();
    if (!check(LEFT_CURLY_BRACE)) {
      if (tag.empty()) fail(kw, "enum needs a tag or a body");
      return ty;
    }
    advance();
    auto node = std::make_shared<Decl::Enum>();
    node->tok = kw; node->tag = tag;
    int32_t next = 0;
    while (!check(RIGHT_CURLY_BRACE) && !check(T_EOF)) {
      token_t nt = expect(IDENTIFIER, "enumerator name");
      if (enumConsts.count(nt->lexeme)) fail(nt, "redefinition of enumerator '" + nt->lexeme + "'");
      if (typedefs.count(nt->lexeme)) fail(nt, "'" + nt->lexeme + "' is already a type name");
      if (match(ASSIGN)) next = constExpr();
      enumConsts[nt->lexeme] = next;
      node->items.push_back({nt->lexeme, next});
      next++;
      if (!match(COMMA)) break;
    }
    expect(RIGHT_CURLY_BRACE, "'}'");
    s.defined = true;
    s.node = node;
    return ty;
  }

  // Parses the `* name [N] (params)` part. `params` is non null where a function declarator is allowed.
  Type* declarator(Type* base, std::string& name, token_t& nameTok, std::vector<Decl::Param>* params, bool abstractOk) {
    while (check(STAR)) {
      advance();
      base = Types::ptr(base, base->kind != Type::PTR && base->isConst, base->kind != Type::PTR && base->isVolatile);
      while (check(W_CONST) || check(W_VOLATILE)) { if (check(W_CONST)) base = Types::selfConstOf(base); advance(); }     // `* const`: the pointer itself is read only (`* volatile` on the pointer is ignored)
    }
    // nested declarator: `void (*handler)(uint8_t)`, `uint8_t (*table[4])(void)`
    if (check(LEFT_BRACE) && checkAt(1, STAR)) {
      size_t inner = pos + 1, p = pos;
      int depth = 0;
      do {
        if (toks[p]->token == LEFT_BRACE) depth++;
        else if (toks[p]->token == RIGHT_BRACE) depth--;
        else if (toks[p]->token == T_EOF) fail(cur(), "unbalanced '(' in declarator");
        p++;
      } while (depth > 0);
      pos = p;                                           // the suffixes after `)` belong to the pointee
      std::vector<Decl::Param> dummy;
      Type* t = suffixes(base, &dummy, nullptr);
      size_t after = pos;
      pos = inner;
      Type* r = declarator(t, name, nameTok, nullptr, abstractOk);
      if (pos != p - 1) fail(cur(), "unexpected '" + cur()->lexeme + "' in declarator");
      pos = after;
      return r;
    }

    name.clear();
    nameTok = cur();
    if (check(IDENTIFIER)) { nameTok = cur(); name = advance()->lexeme; }
    else if (!abstractOk) fail(cur(), "expected a name, found '" + cur()->lexeme + "'");

    return suffixes(base, params, params);
  }

  // `(params)` and `[N]...` after a name. `fnParams` non null where a function declarator is allowed here.
  Type* suffixes(Type* base, std::vector<Decl::Param>* fnParams, std::vector<Decl::Param>* paramsHint) {
    (void)paramsHint;
    if (check(LEFT_BRACE)) {
      if (!fnParams) fail(cur(), "unexpected '(' in declarator");
      advance();
      std::vector<Type*> ptypes;
      paramList(*fnParams, ptypes);
      return Types::func(base, ptypes);
    }

    std::vector<std::pair<uint32_t, token_t>> dims;
    while (check(LEFT_SQUARE_BRACE)) {
      token_t b = advance();
      if (check(RIGHT_SQUARE_BRACE)) dims.push_back({0, b});
      else {
        int32_t n = constExpr();
        if (n <= 0 || n > 0xFFFF) fail(b, "bad array size " + std::to_string(n));
        dims.push_back({(uint32_t)n, b});
      }
      expect(RIGHT_SQUARE_BRACE, "']'");
    }
    for (size_t i = dims.size(); i-- > 0;) {
      if (dims[i].first == 0 && i != 0) fail(dims[i].second, "only the first array dimension may be empty");
      if (base->isVoid()) fail(dims[i].second, "array of void");
      if (base->isFunc()) fail(dims[i].second, "array of functions");
      base = Types::array(base, dims[i].first);
    }
    return base;
  }

  void paramList(std::vector<Decl::Param>& out, std::vector<Type*>& types) {
    if (match(RIGHT_BRACE)) return;
    if (check(W_VOID) && checkAt(1, RIGHT_BRACE)) { advance(); advance(); return; }
    for (;;) {
      Spec s = spec();
      if (s.isStatic || s.isExtern || s.isTypedef) fail(cur(), "storage class not allowed on a parameter");
      Decl::Param p;
      p.tok = cur();
      Type* t = declarator(s.type, p.name, p.tok, nullptr, true);
      if (t->isVoid()) fail(p.tok, "parameter declared void");
      if (t->isStruct()) fail(p.tok, "structs cannot be passed by value, pass a pointer");
      if (t->isArray()) t = Types::ptr(t->base, t->base->isConst, t->base->isVolatile);       // decays
      p.type = t;
      out.push_back(p);
      types.push_back(t);
      if (match(COMMA)) continue;
      break;
    }
    expect(RIGHT_BRACE, "')' after parameters");
  }

  // -------------------------------------------------------------------------- declarations
  void top(std::vector<stmt_t>& out) {
    if (match(SEMICOLON)) return;
    if (check(IDENTIFIER) && cur()->lexeme.compare(0, 9, "__zz_opt_") == 0) { optPragma(); return; }
    if (check(IDENTIFIER) && cur()->lexeme.compare(0, 9, "__zz_reg_") == 0) {      // `#pragma reg IY`: for the next global variable
      if (!pendingReg.empty()) fail(cur(), "#pragma reg " + pendingReg + " is followed by another #pragma reg, it belongs in front of a variable");
      pendingRegTok = cur(); pendingReg = cur()->lexeme.substr(9);
      if (pendingReg.size() > 2 && pendingReg.compare(pendingReg.size() - 2, 2, "_S") == 0) pendingReg.replace(pendingReg.size() - 2, 2, "'");     // BC_S -> BC'
      advance(); match(SEMICOLON);
      return;
    }
    if (check(IDENTIFIER) && cur()->lexeme == "__zz_used") {                              // `#pragma used`: for the next function
      if (pendingUsed) fail(cur(), "#pragma used is followed by another #pragma used, it belongs in front of a function");
      pendingUsed = true; pendingUsedTok = cur();
      advance(); match(SEMICOLON);
      return;
    }
    if (check(IDENTIFIER) && cur()->lexeme == "used" && (isTypeStart(1) || checkAt(1, W_STATIC) || checkAt(1, W_INTERRUPT) || checkAt(1, W_NAKED)))
      fail(cur(), "the `used` keyword is now a pragma: write `#pragma used` on the line before the function");
    if (pendingUsed && (check(ASM_BLOCK) || check(W_ASM))) fail(pendingUsedTok, "#pragma used must be followed by a function");
    if (!pendingReg.empty() && (check(ASM_BLOCK) || check(W_ASM))) fail(pendingRegTok, "#pragma reg " + pendingReg + " must be followed by a global variable");
    if (check(ASM_BLOCK)) { out.push_back(asmBlock()); return; }
    if (check(W_ASM)) { out.push_back(asmString()); return; }
    declaration(out, true);
  }

  // `#pragma optimize ...` arrives as `__zz_opt_set_3;` `__zz_opt_default;` `__zz_opt_push_1;` `__zz_opt_pop;`
  //   `optimize N`            the next function with a body only (then back to the level in effect before)
  //   `optimize ON on` ... `off`    every function in between
  int curOpt = -1, pendingOpt = -1, bodyBase = -1;
  std::vector<int> optStack;
  // the markers in front of a statement; returns the level that statement is compiled at (-1 = the one of the function)
  void stmtPragmas() {
    while (check(IDENTIFIER) && cur()->lexeme.compare(0, 9, "__zz_opt_") == 0) optPragma();
    if (check(IDENTIFIER) && cur()->lexeme.compare(0, 9, "__zz_reg_") == 0) fail(cur(), "#pragma reg is only allowed in front of a global variable, not inside a function");
    if (check(IDENTIFIER) && cur()->lexeme == "__zz_used") fail(cur(), "#pragma used is only allowed in front of a function, not inside one");
  }
  std::string pendingReg; token_t pendingRegTok;        // `#pragma reg X` waiting for its variable
  bool pendingUsed = false; token_t pendingUsedTok;     // `#pragma used` waiting for its function
  int regTaken = 0;
  int takeStmtOpt() {
    int l = pendingOpt >= 0 ? pendingOpt : (curOpt != bodyBase ? curOpt : -1);
    pendingOpt = -1;
    return l;
  }
  void optPragma() {
    token_t t = cur();
    std::string w = t->lexeme.substr(9);
    advance();
    match(SEMICOLON);
    auto lv = [](const std::string& s) { return s == "default" ? -1 : s[0] - '0'; };
    if (w.compare(0, 4, "set_") == 0) pendingOpt = lv(w.substr(4));
    else if (w == "default") pendingOpt = -1;
    else if (w.compare(0, 5, "push_") == 0) { optStack.push_back(curOpt); curOpt = lv(w.substr(5)); }
    else if (w == "pop") {
      if (optStack.empty()) fail(t, "#pragma optimize pop without a matching push");
      curOpt = optStack.back(); optStack.pop_back();
    }
  }

  void declaration(std::vector<stmt_t>& out, bool global) {
    token_t start = cur();
    regTaken = 0;
    Spec s = spec();

    if (check(SEMICOLON)) {                 // `struct foo { ... };`  `enum { A, B };`
      advance();
      if (s.node) out.push_back(s.node);
      return;
    }
    if (s.node) out.push_back(s.node);

    for (;;) {
      std::string name; token_t nameTok = cur();
      std::vector<Decl::Param> params;
      Type* t = declarator(s.type, name, nameTok, global ? &params : nullptr, false);

      if (s.isTypedef) {
        if (typedefs.count(name)) {
          if (!Types::same(typedefs[name], t)) fail(nameTok, "conflicting typedef '" + name + "'");
        }
        if (enumConsts.count(name)) fail(nameTok, "'" + name + "' is an enumerator");
        typedefs[name] = t;
        auto n = std::make_shared<Decl::Typedef>();
        n->tok = nameTok; n->name = name; n->type = t;
        out.push_back(n);
        if (!pendingReg.empty()) fail(pendingRegTok, "#pragma reg " + pendingReg + " is for a variable, not for a typedef");
        if (pendingUsed) fail(pendingUsedTok, "#pragma used is for a function, not for a typedef");
      } else if (t->isFunc()) {
        if (!pendingReg.empty()) fail(pendingRegTok, "#pragma reg " + pendingReg + " is for a variable, '" + name + "' is a function");
        function(out, s, name, nameTok, t, params);
        return;                              // a function ends the declaration
      } else {
        variable(out, s, name, nameTok, t, global);
      }
      if (match(COMMA)) continue;
      break;
    }
    expect(SEMICOLON, "';' after declaration");
    if (!pendingReg.empty()) fail(pendingRegTok, "#pragma reg " + pendingReg + " must be followed by a global variable");
    (void)start;
  }

  void variable(std::vector<stmt_t>& out, Spec& s, const std::string& name, const token_t& nameTok, Type* t, bool global) {
    if (pendingUsed) fail(pendingUsedTok, "#pragma used is for a function, '" + name + "' is a variable");
    if (t->isVoid()) fail(nameTok, "variable '" + name + "' declared void");
    if (enumConsts.count(name)) fail(nameTok, "'" + name + "' is an enumerator");
    if (typedefs.count(name)) fail(nameTok, "'" + name + "' is a type name");
    if (t->isStruct() && !t->sdef->complete) fail(nameTok, "variable '" + name + "' has incomplete type " + Types::str(t));

    auto v = std::make_shared<Decl::Var>();
    v->tok = nameTok;
    v->name = name;
    v->isStatic = s.isStatic;
    v->isExtern = s.isExtern;
    if (s.isExtern && !global) fail(nameTok, "local extern declarations are not supported");
    if (!pendingReg.empty()) {
      if (!global) fail(pendingRegTok, "#pragma reg is only allowed in front of a global variable");
      v->reg = pendingReg; pendingReg.clear(); regTaken = 1;
      if (s.isExtern) fail(nameTok, "a variable in a register cannot be extern");
      if (t->isArray() || t->isStruct()) fail(nameTok, "'" + name + "' is " + std::string(t->isArray() ? "an array" : "a struct") + ", it does not fit into register " + v->reg);
    } else if (regTaken) fail(nameTok, "#pragma reg is for one variable, give '" + name + "' its own pragma");
    if (isIdent("__at")) {
      advance();
      expect(LEFT_BRACE, "'('");
      int32_t a = constExpr();
      expect(RIGHT_BRACE, "')'");
      if (a < 0 || a > 0xFFFF) fail(nameTok, "address out of range");
      if (!global) fail(nameTok, "__at is only allowed on globals");
      v->hasAddr = true; v->addr = (uint32_t)a;
    }

    if (match(ASSIGN)) {
      if (s.isExtern) fail(nameTok, "extern variable cannot have an initializer");
      if (v->hasAddr) fail(nameTok, "a variable with __at cannot have an initializer");
      v->init = initializer();
      // `uint8_t a[] = {1,2,3}`  /  `char s[] = "text"`
      if (t->isArray() && t->count == 0) {
        uint32_t n = 0;
        if (auto* arr = dynamic_cast<Expr::Array*>(v->init.get())) {
          n = (uint32_t)arr->elems.size();
          if (!arr->desig.empty()) {                            // `[7] = x` makes the array at least 8 long
            int64_t cur = 0, hi = 0;
            for (auto& ch : arr->desig) {
              if (!ch.empty()) { if (ch[0].field) fail(ch[0].tok, "'.member' designator in an array initializer"); cur = ch[0].index; }
              if (cur < 0) fail(nameTok, "negative array index in initializer");
              hi = std::max(hi, ++cur);
            }
            n = (uint32_t)hi;
          }
        }
        else if (auto* lit = dynamic_cast<Expr::Literal*>(v->init.get())) {
          if (lit->kind == Expr::Literal::STR) n = (uint32_t)lit->bytes.size() + 1;
        }
        if (n == 0) fail(nameTok, "cannot deduce the size of array '" + name + "'");
        t = Types::array(t->base, n);
      }
    } else if (t->isArray() && t->count == 0 && !s.isExtern) {
      fail(nameTok, "array '" + name + "' needs a size or an initializer");
    }

    v->type = t;
    v->isConst = Types::readOnly(t);
    out.push_back(v);
  }

  expr_t initializer() {
    if (!check(LEFT_CURLY_BRACE)) return assignment();
    token_t open = advance();
    std::vector<expr_t> elems;
    std::vector<std::vector<Expr::Array::Desig>> desig;
    bool any = false;
    while (!check(RIGHT_CURLY_BRACE) && !check(T_EOF)) {
      // `.member = v`, `[index] = v`, `.a.b = v`, `[1].x = v`
      std::vector<Expr::Array::Desig> chain;
      while (check(OP_DOT) || check(LEFT_SQUARE_BRACE)) {
        Expr::Array::Desig dz;
        dz.tok = cur();
        if (match(OP_DOT)) { dz.field = true; dz.name = expect(IDENTIFIER, "member name after '.'")->lexeme; }
        else {
          advance();
          dz.index = constExpr();
          expect(RIGHT_SQUARE_BRACE, "']'");
        }
        chain.push_back(dz);
      }
      if (!chain.empty()) { expect(ASSIGN, "'=' after the designator"); any = true; }
      elems.push_back(initializer());
      desig.push_back(std::move(chain));
      if (!match(COMMA)) break;
    }
    expect(RIGHT_CURLY_BRACE, "'}'");
    auto a = std::make_shared<Expr::Array>(std::move(elems));
    if (any) a->desig = std::move(desig);
    a->tok = open;
    return a;
  }

  static bool isReg(const std::string& r) {
    static const char* regs[] = {"A", "B", "C", "D", "E", "H", "L", "AF", "BC", "DE", "HL", "IX", "IY", "F"};
    for (auto x : regs) if (r == x) return true;
    return false;
  }

  std::vector<std::string> regList() {
    std::vector<std::string> r;
    expect(LEFT_BRACE, "'('");
    if (!check(RIGHT_BRACE)) {
      do {
        token_t t = expect(IDENTIFIER, "register name");
        std::string n = Upper(t->lexeme);
        if (!isReg(n)) fail(t, "unknown register '" + t->lexeme + "'");
        r.push_back(n);
      } while (match(COMMA));
    }
    expect(RIGHT_BRACE, "')'");
    return r;
  }

  void bindingClause(Decl::Func* f) {
    // asm("@LABEL", in(HL, A), out(HL), clobber(AF, BC))
    advance();                                           // asm
    expect(LEFT_BRACE, "'('");
    token_t l = expect(STRING, "routine label string");
    f->bind.bound = true;
    f->bind.label = l->literal;
    while (match(COMMA)) {
      token_t kw = expect(IDENTIFIER, "in / out / clobber");
      if (kw->lexeme == "in") f->bind.in = regList();
      else if (kw->lexeme == "out") {
        auto r = regList();
        if (r.size() != 1) fail(kw, "out(...) takes exactly one register");
        f->bind.out = r[0];
      } else if (kw->lexeme == "clobber") { f->bind.clobber = regList(); f->bind.hasClobber = true; }
      else fail(kw, "expected in / out / clobber, found '" + kw->lexeme + "'");
    }
    expect(RIGHT_BRACE, "')'");
  }

  void function(std::vector<stmt_t>& out, Spec& s, const std::string& name, const token_t& nameTok, Type* ft, std::vector<Decl::Param>& params) {
    if (ft->base->isStruct()) fail(nameTok, "functions cannot return structs, use a pointer");
    if (ft->base->isArray()) fail(nameTok, "functions cannot return arrays");

    auto f = std::make_shared<Decl::Func>();
    f->tok = nameTok;
    f->name = name;
    f->ret = ft->base;
    f->type = ft;
    f->params = params;
    f->isStatic = s.isStatic;
    f->isExtern = s.isExtern;
    f->isNaked = s.isNaked;
    f->isInterrupt = s.isInterrupt;
    f->isUsedMark = s.isUsedMark || pendingUsed;
    f->isInline = s.isInline;
    pendingUsed = false;

    if (check(W_ASM)) {
      bindingClause(f.get());
      // a definition may only name its label: `void tick() asm("@TIMER_CT1_EXEC") { ... }`
      if (!s.isExtern && (!f->bind.in.empty() || !f->bind.out.empty() || f->bind.hasClobber))
        fail(nameTok, "in(...) / out(...) / clobber(...) are only for extern declarations");
      if (!s.isExtern && !check(LEFT_CURLY_BRACE)) fail(nameTok, "asm(\"label\") on a function that is not extern needs a body");
    }

    if (check(LEFT_CURLY_BRACE)) {
      if (s.isExtern) fail(nameTok, "extern function cannot have a body");
      for (auto& p : f->params) {
        if (p.name.empty()) fail(p.tok, "parameter name omitted in function definition");
        if (enumConsts.count(p.name)) fail(p.tok, "'" + p.name + "' is an enumerator");
      }
      f->optLevel = pendingOpt >= 0 ? pendingOpt : curOpt;
      pendingOpt = -1;
      int savedBase = bodyBase;
      bodyBase = curOpt;                         // a `push` inside the body (curOpt moves away from this) tags its statements
      try { f->body = block(); } catch (...) { bodyBase = savedBase; throw; }
      bodyBase = savedBase;
    } else {
      expect(SEMICOLON, "';' or function body");
    }
    out.push_back(f);
  }

  // -------------------------------------------------------------------------- statements
  std::shared_ptr<Stmt::Block> block() {
    auto b = std::make_shared<Stmt::Block>();
    b->tok = expect(LEFT_CURLY_BRACE, "'{'");
    while (!check(RIGHT_CURLY_BRACE) && !check(T_EOF)) {
      try { statement(b->body); }
      catch (ParseError&) { syncInBlock(); }
    }
    expect(RIGHT_CURLY_BRACE, "'}'");
    return b;
  }

  void syncInBlock() {
    while (!check(T_EOF)) {
      TokenT t = cur()->token;
      if (t == SEMICOLON) { advance(); return; }
      if (t == RIGHT_CURLY_BRACE) return;
      if (t == LEFT_CURLY_BRACE) { int d = 0; do { if (check(LEFT_CURLY_BRACE)) d++; if (check(RIGHT_CURLY_BRACE)) d--; advance(); } while (d > 0 && !check(T_EOF)); return; }
      advance();
    }
  }

  // `{...}` inside asm: a constant expression (numbers, #define values, enumerators, sizeof, ( ) casts and the C operators) becomes its
  // value right here, so `LD ({MEMORY_SRAM}), HL` and `LD HL, {MEMORY_SIZE - sizeof(uint16_t)}` need no assembler macros.
  // A lone name is left alone: it is a variable, local or function that Semantic resolves.
  static std::string asmNumber(int32_t v) {
    char b[24];
    if (v < 0) snprintf(b, sizeof b, "-%lld", -(long long)v);
    else if (v < 10) snprintf(b, sizeof b, "%d", v);
    else if (v <= 0xFF) snprintf(b, sizeof b, "0x%02X", v);
    else if (v <= 0xFFFF) snprintf(b, sizeof b, "0x%04X", v);
    else snprintf(b, sizeof b, "0x%X", v);
    return b;
  }

  int32_t asmEval(const std::string& inner, const token_t& at, int lineOff) {
    Lexer lx(inner);
    std::vector<token_t> sub;
    for (;;) {
      token_t t = lx.next();
      sub.push_back(std::make_shared<Token>(Token(t->token, t->lexeme, t->literal, at->col, at->line + lineOff)));   // errors point at the asm block
      if (t->token == T_EOF) break;
    }
    if (!lx.errors.empty()) fail(at, "cannot read {" + inner + "} in asm");
    std::vector<token_t> saved; saved.swap(toks);
    size_t savedPos = pos;
    toks = sub; pos = 0;
    int32_t v = 0;
    try {
      token_t first = cur();
      expr_t e = ternary();
      if (!check(T_EOF)) fail(cur(), "unexpected '" + cur()->lexeme + "' in {" + inner + "}");
      if (!fold(e, v)) fail(first, "{" + inner + "} is not a constant: inside braces only numbers, #define values, enumerators, sizeof(type) and operators can be calculated (a lone variable, local or function name is fine)");
    } catch (...) { toks.swap(saved); pos = savedPos; throw; }
    toks.swap(saved); pos = savedPos;
    return v;
  }

  std::string asmValues(const std::string& text, const token_t& at) {
    std::string out;
    int line = 0;
    for (size_t i = 0; i < text.size();) {
      char c = text[i];
      if (size_t j = Utils::AsmSkip(text, i); j > i) { out += text.substr(i, j - i); i = j; continue; }   // comment, string, 'c'
      if (c == '\n') line++;
      if (c != '{') { out += c; i++; continue; }
      int depth = 1; size_t e = i + 1;
      while (e < text.size() && depth > 0) { if (text[e] == '{') depth++; else if (text[e] == '}') depth--; e++; }
      if (depth) fail(at, "unterminated { in asm");
      std::string inner = Trim(text.substr(i + 1, e - i - 2));
      if (inner.empty()) fail(at, "empty {} in asm");
      bool name = isalpha((unsigned char)inner[0]) || inner[0] == '_';
      for (char ch : inner) if (!isalnum((unsigned char)ch) && ch != '_') name = false;
      if (name && !enumConsts.count(inner)) out += text.substr(i, e - i);                            // {variable}
      else out += asmNumber(asmEval(inner, at, line));
      i = e;
    }
    return out;
  }

  stmt_t asmBlock() {
    token_t t = advance();
    auto a = std::make_shared<Stmt::Asm>(asmValues(t->literal, t));
    a->tok = t;
    return a;
  }

  stmt_t asmString() {
    token_t t = advance();
    expect(LEFT_BRACE, "'('");
    std::string text;
    token_t s = expect(STRING, "asm string");
    text = s->literal;
    while (check(STRING)) text += advance()->literal;
    expect(RIGHT_BRACE, "')'");
    expect(SEMICOLON, "';'");
    auto a = std::make_shared<Stmt::Asm>(asmValues(text, t));
    a->tok = t;
    return a;
  }

  // a single statement, local declarations may add several
  void statement(std::vector<stmt_t>& out) {
    stmtPragmas();
    if (check(RIGHT_CURLY_BRACE)) { pendingOpt = -1; return; }          // a pragma at the end of a block has nothing to apply to
    int lv = takeStmtOpt();
    size_t first = out.size();
    if (isDeclStart()) declaration(out, false);
    else out.push_back(single());
    if (lv >= 0) for (size_t i = first; i < out.size(); i++) out[i]->optLevel = lv;
  }

  stmt_t single() {
    stmtPragmas();
    int lv = takeStmtOpt();
    stmt_t s = singleStmt();
    if (lv >= 0) s->optLevel = lv;
    return s;
  }

  // nesting limit: a source like 100000 times `(` must be an error, not a stack overflow of the compiler
  int nest[2] = {0, 0};                                              // statements nest much cheaper than expressions: a long `else if` ladder is fine
  struct NestGuard {
    Parser& p; int k;
    NestGuard(Parser& q, const token_t& t, int kind, int lim) : p(q), k(kind) { if (++p.nest[k] > lim) { p.nest[k]--; p.fail(t, "nested too deeply (more than " + std::to_string(lim) + " levels)"); } }
    ~NestGuard() { p.nest[k]--; }
  };

  stmt_t singleStmt() {
    token_t t = cur();
    NestGuard guard(*this, t, 0, 2000);
    switch (t->token) {
      case SEMICOLON: { advance(); auto b = std::make_shared<Stmt::Block>(); b->tok = t; return b; }
      case LEFT_CURLY_BRACE: return block();
      case ASM_BLOCK: return asmBlock();
      case W_ASM: return asmString();
      case W_IF: {
        advance();
        auto n = std::make_shared<Stmt::If>(); n->tok = t;
        expect(LEFT_BRACE, "'(' after if");
        if (isDeclStart()) {                       // if (const uint16_t x = f()) ...   x lives in the if and its else
          auto scope = std::make_shared<Stmt::Block>(); scope->tok = t;
          Spec sp = spec();
          std::string name; token_t nameTok = cur();
          Type* ty = declarator(sp.type, name, nameTok, nullptr, false);
          if (sp.isTypedef || sp.isStatic || sp.isExtern || ty->isFunc() || !check(ASSIGN))
            fail(nameTok, "a declaration in a condition must be a plain variable with an initializer");
          if (sp.node) scope->body.push_back(sp.node);
          variable(scope->body, sp, name, nameTok, ty, false);
          expect(RIGHT_BRACE, "')'");
          auto var = std::make_shared<Expr::Var>(name); var->tok = nameTok;
          n->cond = var;
          n->then = body();
          if (match(W_ELSE)) n->els = body();
          scope->body.push_back(n);
          return scope;
        }
        n->cond = expression();
        expect(RIGHT_BRACE, "')'");
        n->then = body();
        if (match(W_ELSE)) n->els = body();
        return n;
      }
      case W_WHILE: {
        advance();
        auto n = std::make_shared<Stmt::While>(); n->tok = t;
        expect(LEFT_BRACE, "'(' after while");
        n->cond = expression();
        expect(RIGHT_BRACE, "')'");
        n->body = body();
        return n;
      }
      case W_DO: {
        advance();
        auto n = std::make_shared<Stmt::Do>(); n->tok = t;
        n->body = body();
        expect(W_WHILE, "'while' after do body");
        expect(LEFT_BRACE, "'('");
        n->cond = expression();
        expect(RIGHT_BRACE, "')'");
        expect(SEMICOLON, "';'");
        return n;
      }
      case W_FOR: {
        advance();
        auto n = std::make_shared<Stmt::For>(); n->tok = t;
        expect(LEFT_BRACE, "'(' after for");
        if (!check(SEMICOLON)) {
          if (isDeclStart()) {
            std::vector<stmt_t> d;
            declaration(d, false);                 // eats the ';'
            if (d.size() == 1) n->init = d[0];
            else { auto b = std::make_shared<Stmt::Block>(); b->tok = t; b->body = d; n->init = b; }
          } else {
            auto es = std::make_shared<Stmt::ExprStmt>(expression()); es->tok = t;
            n->init = es;
            expect(SEMICOLON, "';'");
          }
        } else advance();
        if (!check(SEMICOLON)) n->cond = expression();
        expect(SEMICOLON, "';'");
        if (!check(RIGHT_BRACE)) n->step = expression();
        expect(RIGHT_BRACE, "')'");
        n->body = body();
        return n;
      }
      case W_RETURN: {
        advance();
        auto n = std::make_shared<Stmt::Return>(); n->tok = t;
        if (!check(SEMICOLON)) n->value = expression();
        expect(SEMICOLON, "';' after return");
        return n;
      }
      case W_BREAK: { advance(); expect(SEMICOLON, "';'"); auto n = std::make_shared<Stmt::Break>(); n->tok = t; return n; }
      case W_CONTINUE: { advance(); expect(SEMICOLON, "';'"); auto n = std::make_shared<Stmt::Continue>(); n->tok = t; return n; }
      case W_GOTO: {
        advance();
        token_t l = expect(IDENTIFIER, "label name");
        expect(SEMICOLON, "';'");
        auto n = std::make_shared<Stmt::Goto>(l->lexeme); n->tok = t;
        return n;
      }
      case W_SWITCH: {
        advance();
        auto n = std::make_shared<Stmt::Switch>(); n->tok = t;
        expect(LEFT_BRACE, "'(' after switch");
        n->cond = expression();
        expect(RIGHT_BRACE, "')'");
        if (!check(LEFT_CURLY_BRACE)) fail(cur(), "switch needs a { } body");
        n->body = block();
        return n;
      }
      case W_CASE: {
        advance();
        auto n = std::make_shared<Stmt::Case>(); n->tok = t;
        n->cv = constExpr();
        expect(COLON, "':' after case");
        return n;
      }
      case W_DEFAULT: {
        advance();
        expect(COLON, "':' after default");
        auto n = std::make_shared<Stmt::Case>(); n->tok = t; n->isDefault = true;
        return n;
      }
      case IDENTIFIER:
        if (checkAt(1, COLON)) {
          advance(); advance();
          auto n = std::make_shared<Stmt::Label>(t->lexeme); n->tok = t;
          return n;
        }
        break;
      default: break;
    }
    auto es = std::make_shared<Stmt::ExprStmt>(expression());
    es->tok = t;
    expect(SEMICOLON, "';' after expression");
    return es;
  }

  // body of if / while / for: a lone declaration is not allowed, wrap anything into a scope
  stmt_t body() {
    if (isDeclStart()) fail(cur(), "a declaration is not allowed here, use a { } block");
    return single();
  }

  // -------------------------------------------------------------------------- expressions
  expr_t mark(expr_t e, const token_t& t) { e->tok = t; return e; }

  expr_t expression() {
    expr_t e = assignment();
    while (check(COMMA)) {
      token_t t = advance();
      e = mark(std::make_shared<Expr::Comma>(e, assignment()), t);
    }
    return e;
  }

  expr_t assignment() {
    expr_t l = ternary();
    switch (cur()->token) {
      case ASSIGN: case ASSIGN_PLUS: case ASSIGN_MINUS: case ASSIGN_MUL: case ASSIGN_DIV: case ASSIGN_MOD:
      case ASSIGN_BIT_OR: case ASSIGN_BIT_AND: case ASSIGN_BIT_XOR: case ASSIGN_SHL: case ASSIGN_SHR: {
        token_t t = advance();
        expr_t r = assignment();
        return mark(std::make_shared<Expr::Assign>(t->token, l, r), t);
      }
      default: return l;
    }
  }

  expr_t ternary() {
    expr_t c = logicOr();
    if (check(QUESTION_MARK)) {
      token_t t = advance();
      expr_t a = expression();
      expect(COLON, "':' in ?:");
      expr_t b = ternary();
      return mark(std::make_shared<Expr::Ternary>(c, a, b), t);
    }
    return c;
  }

  template <class Next>
  expr_t leftAssoc(std::initializer_list<TokenT> ops, Next next) {
    expr_t l = (this->*next)();
    for (;;) {
      bool hit = false;
      for (TokenT o : ops) if (check(o)) { hit = true; break; }
      if (!hit) return l;
      token_t t = advance();
      expr_t r = (this->*next)();
      l = mark(std::make_shared<Expr::Binary>(t->token, l, r), t);
    }
  }

  expr_t logicOr()  { return leftAssoc({OP_OR}, &Parser::logicAnd); }
  expr_t logicAnd() { return leftAssoc({OP_AND}, &Parser::bitOr); }
  expr_t bitOr()    { return leftAssoc({BIT_OR}, &Parser::bitXor); }
  expr_t bitXor()   { return leftAssoc({BIT_XOR}, &Parser::bitAnd); }
  expr_t bitAnd()   { return leftAssoc({AMPERSAND}, &Parser::equality); }
  expr_t equality() { return leftAssoc({OP_EQUAL, OP_NOT_EQUAL}, &Parser::relational); }
  expr_t relational() { return leftAssoc({OP_LESS, OP_LESS_OR_EQUAL, OP_MORE, OP_MORE_OR_EQUAL}, &Parser::shift); }
  expr_t shift()    { return leftAssoc({BIT_LEFT_SHIFT, BIT_RIGHT_SHIFT}, &Parser::additive); }
  expr_t additive() { return leftAssoc({OP_PLUS, OP_MINUS}, &Parser::multiplicative); }
  expr_t multiplicative() { return leftAssoc({STAR, OP_DIV, OP_MOD}, &Parser::unary); }

  // `(` type `)` : a type name at the current position?
  bool castAhead() const { return check(LEFT_BRACE) && isTypeStart(1); }

  Type* typeName() {
    Spec s = spec();
    if (s.isStatic || s.isExtern || s.isTypedef) fail(cur(), "storage class in a type name");
    std::string n; token_t nt = cur();
    return declarator(s.type, n, nt, nullptr, true);
  }

  expr_t unary() {
    token_t t = cur();
    NestGuard guard(*this, t, 1, 500);
    switch (t->token) {
      case OP_MINUS: case OP_PLUS: case OP_NOT: case BIT_NOT: case STAR: case AMPERSAND: case OP_INC: case OP_DEC: {
        advance();
        expr_t e = unary();
        return mark(std::make_shared<Expr::Unary>(t->token, e), t);
      }
      case W_SIZEOF: {
        advance();
        if (castAhead()) {
          advance();
          Type* ty = typeName();
          expect(RIGHT_BRACE, "')'");
          return mark(std::make_shared<Expr::Sizeof>(ty, nullptr), t);
        }
        return mark(std::make_shared<Expr::Sizeof>(nullptr, unary()), t);
      }
      case LEFT_BRACE:
        if (castAhead()) {
          advance();
          Type* ty = typeName();
          expect(RIGHT_BRACE, "')' after cast type");
          return mark(std::make_shared<Expr::Cast>(ty, unary()), t);
        }
        break;
      default: break;
    }
    return postfix();
  }

  expr_t postfix() {
    expr_t e = primary();
    for (;;) {
      token_t t = cur();
      if (t->token == LEFT_SQUARE_BRACE) {
        advance();
        expr_t i = expression();
        expect(RIGHT_SQUARE_BRACE, "']'");
        e = mark(std::make_shared<Expr::Index>(e, i), t);
      } else if (t->token == LEFT_BRACE) {
        advance();
        std::vector<expr_t> args;
        if (!check(RIGHT_BRACE)) {
          do args.push_back(assignment()); while (match(COMMA));
        }
        expect(RIGHT_BRACE, "')' after arguments");
        e = mark(std::make_shared<Expr::Invoke>(e, args), t);
      } else if (t->token == OP_DOT || t->token == OP_ARROW) {
        advance();
        token_t n = expect(IDENTIFIER, "member name");
        e = mark(std::make_shared<Expr::Field>(e, n->lexeme, t->token == OP_ARROW), t);
      } else if (t->token == OP_INC || t->token == OP_DEC) {
        advance();
        e = mark(std::make_shared<Expr::Suffix>(t->token, e), t);
      } else return e;
    }
  }

  expr_t primary() {
    token_t t = cur();
    switch (t->token) {
      case NUMBER: {
        advance();
        long long v = strtoll(t->literal.c_str(), nullptr, 10);
        if (v > 0xFFFFFFFFLL) fail(t, "number too large");
        auto n = std::make_shared<Expr::Literal>(Expr::Literal::NUM, (int32_t)v);
        char last = t->lexeme.empty() ? 0 : t->lexeme.back();
        n->forceUnsigned = (last == 'u' || last == 'U');
        return mark(n, t);
      }
      case FLOAT: {
        advance();
        auto n = std::make_shared<Expr::Literal>(Expr::Literal::FLT, 0);
        n->fvalue = strtod(t->literal.c_str(), nullptr);
        char last = t->lexeme.empty() ? 0 : t->lexeme.back();
        n->fsuffix = (last == 'f' || last == 'F') ? 'f' : (last == 'h' || last == 'H') ? 'h' : 0;
        return mark(n, t);
      }
      case CHAR: {
        advance();
        return mark(std::make_shared<Expr::Literal>(Expr::Literal::CHR, atoi(t->literal.c_str())), t);
      }
      case STRING: {
        advance();
        auto n = std::make_shared<Expr::Literal>(Expr::Literal::STR, 0);
        n->bytes = t->literal;
        while (check(STRING)) n->bytes += advance()->literal;      // "a" "b"
        return mark(n, t);
      }
      case IDENTIFIER: {
        advance();
        auto it = enumConsts.find(t->lexeme);
        if (it != enumConsts.end()) return mark(std::make_shared<Expr::Literal>(Expr::Literal::NUM, it->second), t);
        return mark(std::make_shared<Expr::Var>(t->lexeme), t);
      }
      case LEFT_BRACE: {
        advance();
        expr_t e = expression();
        expect(RIGHT_BRACE, "')'");
        return mark(std::make_shared<Expr::Group>(e), t);
      }
      default:
        fail(t, "expected an expression, found '" + (t->token == T_EOF ? std::string("end of file") : t->lexeme) + "'");
    }
  }

  // -------------------------------------------------------------------------- constant folding
  int32_t constExpr() {
    token_t t = cur();
    expr_t e = ternary();
    int32_t v = 0;
    if (!fold(e, v)) fail(t, "expected a constant expression");
    return v;
  }

  static int32_t truncTo(int32_t v, const Type* t) {
    switch (t->kind) {
      case Type::U8:  return v & 0xFF;
      case Type::I8:  return (int8_t)v;
      case Type::U16: return v & 0xFFFF;
      case Type::I16: return (int16_t)v;
      case Type::PTR: return v & 0xFFFF;
      default: return v;
    }
  }

  bool fold(const expr_t& e, int32_t& v) {
    if (auto* l = dynamic_cast<Expr::Literal*>(e.get())) {
      if (l->kind == Expr::Literal::STR) return false;
      v = l->value; return true;
    }
    if (auto* g = dynamic_cast<Expr::Group*>(e.get())) return fold(g->e, v);
    if (auto* c = dynamic_cast<Expr::Cast*>(e.get())) {
      if (!c->to->isScalar() || !fold(c->e, v)) return false;
      v = truncTo(v, c->to);
      return true;
    }
    if (auto* s = dynamic_cast<Expr::Sizeof*>(e.get())) {
      if (!s->of) return false;
      v = (int32_t)s->of->size();
      return true;
    }
    if (auto* u = dynamic_cast<Expr::Unary*>(e.get())) {
      int32_t a;
      if (!fold(u->e, a)) return false;
      switch (u->op) {
        case OP_MINUS: v = -a; return true;
        case OP_PLUS:  v = a; return true;
        case BIT_NOT:  v = ~a; return true;
        case OP_NOT:   v = !a; return true;
        default: return false;
      }
    }
    if (auto* t = dynamic_cast<Expr::Ternary*>(e.get())) {
      int32_t c, a, b;
      if (!fold(t->cond, c) || !fold(t->a, a) || !fold(t->b, b)) return false;
      v = c ? a : b;
      return true;
    }
    if (auto* b = dynamic_cast<Expr::Binary*>(e.get())) {
      int32_t x, y;
      if (!fold(b->l, x) || !fold(b->r, y)) return false;
      switch (b->op) {
        case OP_PLUS: v = (int32_t)((uint32_t)x + (uint32_t)y); return true;                      // wraps like the target, never overflows in C++
        case OP_MINUS: v = (int32_t)((uint32_t)x - (uint32_t)y); return true;
        case STAR: v = (int32_t)((uint32_t)x * (uint32_t)y); return true;
        case OP_DIV: case OP_MOD:
          if (y == 0) { Diag::error(b->tok->line, b->tok->col, "division by zero in constant expression"); throw ParseError(); }
          if (y == -1) { v = b->op == OP_DIV ? (int32_t)(0u - (uint32_t)x) : 0; return true; }       // INT_MIN / -1 traps in C++
          v = b->op == OP_DIV ? x / y : x % y; return true;
        case BIT_LEFT_SHIFT: v = (y < 0 || y > 31) ? 0 : (int32_t)((uint32_t)x << y); return true;
        case BIT_RIGHT_SHIFT: v = (y < 0 || y > 31) ? 0 : x >> y; return true;
        case AMPERSAND: v = x & y; return true;
        case BIT_OR: v = x | y; return true;
        case BIT_XOR: v = x ^ y; return true;
        case OP_AND: v = x && y; return true;
        case OP_OR: v = x || y; return true;
        case OP_EQUAL: v = x == y; return true;
        case OP_NOT_EQUAL: v = x != y; return true;
        case OP_LESS: v = x < y; return true;
        case OP_LESS_OR_EQUAL: v = x <= y; return true;
        case OP_MORE: v = x > y; return true;
        case OP_MORE_OR_EQUAL: v = x >= y; return true;
        default: return false;
      }
    }
    return false;
  }
};
};
