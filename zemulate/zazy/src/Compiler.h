#pragma once
#include "Preprocessor.h"
#include "Parser/Parser.h"
#include "Parser/Printer.h"
#include "Semantic.h"
#include "Codegen/Codegen.h"

namespace Zazy {

struct CompileOptions {
  Codegen::Options cg;
  bool stdlib = true;
  std::string libDir;                       // folder with zazy.zh
  std::vector<std::string> includeDirs;
  std::vector<std::pair<std::string, std::string>> defines;
  bool dumpTokens = false;
  bool dumpAst = false;
};

/** What one build of the program gives: the text, and per function what it cost and how many speculative transformations (global promotion, walking pointers) it has. */
struct BuildResult {
  bool ok = false;
  std::string text, map;
  std::map<std::string, std::pair<int, int>> cost;     // function label -> loop weighted T-states, bytes
  std::map<std::string, int> cands;                    // function label -> speculative transformations
};

/** preprocess -> parse -> sema -> codegen, once. `mask` decides which promotions may happen (see Semantic::specMask), null = all of them.
 *  Errors are left in Diag for the caller to flush. */
inline BuildResult BuildOnce(const std::string& name, const std::string* text, const CompileOptions& o, const std::map<std::string, uint32_t>* mask) {
  BuildResult br;
  Diag::reset();
  Preprocessor pp;
  for (auto& d : o.includeDirs) pp.includeDirs.push_back(d);
  if (o.stdlib && !o.libDir.empty()) {
    pp.includeDirs.push_back(o.libDir);
    pp.preludes.push_back((std::filesystem::path(o.libDir) / "zazy.zh").string());
  }
  for (auto& d : o.defines) pp.define(d.first, d.second);
  if (o.cg.bare) pp.define("__BARE__", "1");

  std::string pre;
  bool ok = text ? pp.processText(name, *text, pre) : pp.processFile(name, pre);
  if (!ok) return br;

  if (o.dumpTokens) {
    Lexer lx(pre);
    Token::header();
    for (;;) { auto t = lx.next(); t->print(); if (t->token == T_EOF) break; }
  }

  Parser parser(pre);
  auto prog = parser.parse();
  if (Diag::errorCount()) return br;

  Semantic sema;
  sema.optLevel = o.cg.optLevel;
  if (mask) sema.specMask = *mask;
  if (!sema.run(prog)) return br;
  if (o.dumpAst) Printer::print(prog);

  try {
    Codegen::Options cgo = o.cg;
    cgo.map = &br.map;
    Codegen cg(sema, cgo);
    br.text = cg.generate(prog, pp.asmIncludes);
    br.cost = cg.fnCost;
  } catch (std::exception& e) {
    Diag::plain(e.what());
    Diag::errorCount()++;
    return br;
  }
  br.cands = sema.specCount;
  br.ok = true;
  return br;
}

/** The whole compile. -O3 can copy a global into a local while a loop runs (Semantic::promoteGlobals / walkLoop); whether that pays depends on what the
 *  register allocation makes of the copy (a 16 bit value that has to be split, a stack frame that appears ...), which is only known once the
 *  code exists. So a function with speculative transformations is built with all of them, without any, and (2..4 of them) with one at a time;
 *  the variant with the fewest loop weighted T-states wins (equal T-states: fewer bytes, then the direct access). The program is then built
 *  with the winners. A program without any is built once. Returns false after printing the diagnostics. */
inline bool Compile(const std::string& name, const std::string* text, const CompileOptions& o, std::string& asmOut) {
  BuildResult last = BuildOnce(name, text, o, nullptr);
  if (!last.ok) { Diag::flush(); return false; }
  std::map<std::string, uint32_t> chosen;
  if (!last.cands.empty()) {
    const BuildResult all = last;
    const std::map<std::string, std::pair<int, int>>& costAll = all.cost;
    std::map<std::string, uint32_t> none, full;
    for (auto& c : all.cands) { none[c.first] = 0; full[c.first] = c.second >= 32 ? 0xFFFFFFFFu : (1u << c.second) - 1; }
    const BuildResult off = BuildOnce(name, text, o, &none);
    last = off;
    auto less = [](const std::pair<int, int>& a, const std::pair<int, int>& b) { return a.first < b.first || (a.first == b.first && a.second < b.second); };
    std::map<std::string, std::pair<int, int>> best;                           // the cost of the variant that is chosen so far
    if (off.ok) {
      for (auto& c : all.cands) {
        auto a = costAll.find(c.first), d = off.cost.find(c.first);
        if (a == costAll.end() || d == off.cost.end()) { chosen[c.first] = full[c.first]; continue; }   // not emitted in one of the builds (dropped): keep the default
        if (less(a->second, d->second)) { chosen[c.first] = full[c.first]; best[c.first] = a->second; }
        else { chosen[c.first] = 0; best[c.first] = d->second; }
      }
      int maxK = 0;
      for (auto& c : all.cands) if (c.second >= 2 && c.second <= 4) maxK = std::max(maxK, c.second);
      for (int i = 0; i < maxK; i++) {                                         // 2..4 of them: one at a time as well
        std::map<std::string, uint32_t> one = full;
        for (auto& c : all.cands) if (c.second >= 2 && c.second <= 4) one[c.first] = i < c.second ? (1u << i) : 0;
        const BuildResult r = BuildOnce(name, text, o, &one);
        last = r;
        if (!r.ok) continue;
        for (auto& c : all.cands) {
          if (!(c.second >= 2 && c.second <= 4) || i >= c.second || !best.count(c.first)) continue;
          auto it = r.cost.find(c.first);
          if (it != r.cost.end() && less(it->second, best[c.first])) { chosen[c.first] = 1u << i; best[c.first] = it->second; }
        }
      }
    } else for (auto& c : all.cands) chosen[c.first] = full[c.first];
    // nothing is rejected or only the whole function: one of the builds above is the answer
    bool isAll = true, isNone = true;
    for (auto& c : all.cands) { if (chosen[c.first] != full[c.first]) isAll = false; if (chosen[c.first] != 0) isNone = false; }
    if (isAll) last = BuildOnce(name, text, o, nullptr);
    else if (isNone) last = BuildOnce(name, text, o, &none);
    else last = BuildOnce(name, text, o, &chosen);
    if (!last.ok) { Diag::flush(); return false; }
  }
  asmOut = last.text;
  if (o.cg.map) *o.cg.map = last.map;
  Diag::flush();     // warnings
  return true;
}

};
