#pragma once
#include "Preprocessor.h"
#include "Parser/Parser.h"
#include "Parser/Printer.h"
#include "Semantic.h"
#include "Codegen/Codegen.h"
#include "Utils/Timing.h"

namespace Zazy {

struct CompileOptions {
  Codegen::Options cg;
  bool stdlib = true;
  std::string libDir;                       // folder with zazy.zh
  std::vector<std::string> includeDirs;
  std::vector<std::pair<std::string, std::string>> defines;
  bool dumpTokens = false;
  bool dumpAst = false;
  std::string specMode;                     // --spec all | none | FUNC=MASK,...: no profitability builds, the transformations are forced (for measuring them: tests/costloops.py)
  bool report = false;                      // --opt-report: collect what the optimiser decided (off: nothing is recorded, the output is the same)
  Report::Filter reportFilter;
  std::string* reportOut = nullptr;         // the text of the report
};

/** What one build of the program gives: the text, and per function what it cost and how many speculative transformations (global promotion, walking pointers) it has. */
struct BuildResult {
  bool ok = false;
  std::string text, map;
  std::map<std::string, std::pair<int, int>> cost;     // function label -> loop weighted T-states, bytes
  std::map<std::string, int> cands;                    // function label -> speculative transformations
  Report::Data rep;                                    // --opt-report: what this build decided
  std::vector<std::string> diag;                       // its warnings (Diag::messages()), to give back when the build is used again instead of made again
};

/** preprocess -> parse -> sema -> codegen, once. `mask` decides which promotions may happen (see Semantic::specMask), null = all of them.
 *  Errors are left in Diag for the caller to flush. */
inline BuildResult BuildOnce(const std::string& name, const std::string* text, const CompileOptions& o, const std::map<std::string, uint32_t>* mask) {
  BuildResult br;
  Timing::Scope timeBuild("build");
  struct RepScope {                                    // the report collects into this build while it runs
    RepScope(bool on, Report::Data* d) { auto& s = Report::st(); s.enabled = on; s.cur = on ? d : nullptr; s.attribute = false; s.curFn.clear(); }
    ~RepScope() { auto& s = Report::st(); s.cur = nullptr; s.enabled = false; s.attribute = false; }
  } repScope(o.report, &br.rep);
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
  bool ok;
  { Timing::Scope t("preprocess"); ok = text ? pp.processText(name, *text, pre) : pp.processFile(name, pre); }
  if (!ok) return br;

  if (o.dumpTokens) {
    Lexer lx(pre);
    Token::header();
    for (;;) { auto t = lx.next(); t->print(); if (t->token == T_EOF) break; }
  }

  Parser parser(pre);
  std::vector<stmt_t> prog;
  { Timing::Scope t("parse"); prog = parser.parse(); }
  if (Diag::errorCount()) return br;

  Semantic sema;
  sema.optLevel = o.cg.optLevel;
  if (mask) sema.specMask = *mask;
  bool semaOk;
  { Timing::Scope t("semantic"); semaOk = sema.run(prog); }
  if (!semaOk) return br;
  if (o.dumpAst) Printer::print(prog);

  try {
    Codegen::Options cgo = o.cg;
    cgo.map = &br.map;
    Codegen cg(sema, cgo);
    { Timing::Scope t("codegen"); br.text = cg.generate(prog, pp.asmIncludes); }
    br.cost = cg.fnCost;
  } catch (std::exception& e) {
    Diag::plain(e.what());
    Diag::errorCount()++;
    return br;
  }
  br.cands = sema.specCount;
  br.ok = true;
  br.diag = Diag::messages();
  return br;
}

constexpr int kClimbMax = 8;                  // a function with more speculative transformations than this is only built with all and with none
constexpr int kClimbRounds = 4;               // at most this many times a transformation is switched from the best combination so far

/** The whole compile. -O3 can copy a global into a local while a loop runs (Semantic::promoteGlobals / walkLoop); whether that pays depends on what the
 *  register allocation makes of the copy (a 16 bit value that has to be split, a stack frame that appears ...), which is only known once the
 *  code exists, and one transformation can change what another one pays (the registers they share, a stack frame they split). So a function with
 *  speculative transformations is built with all of them, without any, (2..4 of them) with one at a time, and then from the best of those with
 *  one transformation switched at a time while that is cheaper (at most kClimbRounds rounds, functions with up to kClimbMax transformations;
 *  every mask is built once, see tests/interact.py for what it finds that the first three miss). The variant with the fewest loop weighted
 *  T-states wins (equal T-states: fewer bytes, then the one found first). The program is then built with the winners. A program without any is built once. Returns false after printing the diagnostics. */
inline bool Compile(const std::string& name, const std::string* text, const CompileOptions& o, std::string& asmOut) {
  Timing::Scope timeAll("compile");
  BuildResult last = BuildOnce(name, text, o, nullptr);
  if (!last.ok) { Diag::flush(); return false; }
  std::map<std::string, uint32_t> chosen;
  // The builds made so far with the masks they were made with (a function that is not in the map: all of its transformations). The program built
  // with the winning masks is often one of them; it is then not made again (the compile is deterministic: ZAZY_CHECK_REUSE=1 makes it again and compares).
  struct Built { std::map<std::string, uint32_t> m; BuildResult r; };
  std::vector<Built> built;
  if (!o.specMode.empty()) {                          // forced: one build, no comparison
    const std::map<std::string, int> cn = last.cands;
    std::map<std::string, uint32_t> force;
    for (auto& c : cn) force[c.first] = o.specMode == "none" ? 0 : c.second >= 32 ? 0xFFFFFFFFu : (1u << c.second) - 1;
    if (o.specMode != "all" && o.specMode != "none") {      // name=mask[,name=mask]: the mask in bits, the i-th transformation of the function is bit i
      for (size_t q = 0; q < o.specMode.size();) {
        size_t c = o.specMode.find(',', q); if (c == std::string::npos) c = o.specMode.size();
        const std::string item = o.specMode.substr(q, c - q);
        const size_t eq = item.find('=');
        if (eq != std::string::npos) { const std::string nm = item.substr(0, eq); force["@" + nm] = (uint32_t)strtoul(item.c_str() + eq + 1, nullptr, 0); force[nm] = force["@" + nm]; }
        q = c + 1;
      }
    }
    if (!cn.empty()) last = BuildOnce(name, text, o, &force);
    if (!last.ok) { Diag::flush(); return false; }
    asmOut = last.text;
    if (o.cg.map) *o.cg.map = last.map;
    if (o.report && o.reportOut) *o.reportOut = Report::format(last.rep, o.reportFilter, o.cg.optLevel);
    Diag::flush();
    return true;
  }
  // --opt-report: what each build of a function cost (name of the variant, its numbers), and the build with all transformations, which describes them
  std::map<std::string, std::vector<Report::Variant>> vars;
  Report::Data allRep;
  std::map<std::string, int> candCount;
  auto track = [&](const std::string& vname, const BuildResult& b, const std::map<std::string, uint32_t>* m, const std::map<std::string, int>& cn) {
    if (!o.report || !b.ok) return;
    for (auto& c : cn) {
      auto f = b.rep.fn.find(c.first);
      auto k = b.cost.find(c.first);
      if (f == b.rep.fn.end() || k == b.cost.end()) continue;
      Report::Variant v; v.name = vname; v.T = k->second.first; v.B = k->second.second; v.frame = f->second.frame; v.slots = f->second.slots;
      v.mask = c.second >= 32 ? 0xFFFFFFFFu : (1u << c.second) - 1;
      if (m) { auto mk = m->find(c.first); if (mk != m->end()) v.mask = mk->second; }
      if (vname == "combination") {                                           // named by its transformations (--spec bits), the way --spec F=MASK takes them
        v.name = "bits";
        for (int i = 0; i < 32; i++) if (v.mask >> i & 1) v.name += (v.name == "bits" ? " " : "+") + std::to_string(i);
        if (v.mask == 0) v.name = "none enabled";
      }
      vars[c.first].push_back(v);
    }
  };
  if (!last.cands.empty()) {
    const BuildResult all = last;
    if (o.report) { allRep = all.rep; candCount = all.cands; track("all enabled", all, nullptr, all.cands); }
    const std::map<std::string, std::pair<int, int>>& costAll = all.cost;
    std::map<std::string, uint32_t> none, full;
    for (auto& c : all.cands) { none[c.first] = 0; full[c.first] = c.second >= 32 ? 0xFFFFFFFFu : (1u << c.second) - 1; }
    const BuildResult off = BuildOnce(name, text, o, &none);
    built.push_back({full, all});
    built.push_back({none, off});
    last = off;
    track("none enabled", off, &none, all.cands);
    // The search, per function. Every build gives the cost of every function for the mask it was built with, kept in `seen`, so a mask that
    // some build has already made is never built again. Functions are taken as independent of each other: what a function costs does not depend on
    // the masks of the others (not quite true: a callee's register use reaches its callers), so the final build is what is really generated.
    struct Search { int k = 0; uint32_t full = 0, cur = 0; std::map<uint32_t, std::pair<int, int>> seen; std::vector<uint32_t> order; };
    std::map<std::string, Search> S;
    int maxK = 0, maxSingle = 0;
    if (off.ok) {
      for (auto& c : all.cands) {
        auto a = costAll.find(c.first), d = off.cost.find(c.first);
        if (a == costAll.end() || d == off.cost.end()) { chosen[c.first] = full[c.first]; continue; }   // not emitted in one of the builds (dropped): keep the default
        Search& q = S[c.first];
        q.k = c.second; q.full = full[c.first];
        q.seen[0] = d->second; q.order.push_back(0);
        q.seen[q.full] = a->second; q.order.push_back(q.full);
        if (c.second <= kClimbMax) maxK = std::max(maxK, c.second);
        if (c.second >= 2 && c.second <= 4) maxSingle = std::max(maxSingle, c.second);
      }
      auto record = [&](const BuildResult& r, const std::map<std::string, uint32_t>& masks) {
        for (auto& f : S) {
          auto it = r.cost.find(f.first); auto mk = masks.find(f.first);
          if (it == r.cost.end() || mk == masks.end() || f.second.seen.count(mk->second)) continue;
          f.second.seen[mk->second] = it->second; f.second.order.push_back(mk->second);
        }
      };
      auto less = [](const std::pair<int, int>& a, const std::pair<int, int>& b) { return a.first < b.first || (a.first == b.first && a.second < b.second); };
      for (auto& f : S) {                                                      // the better of all and none: a tie keeps none (the direct access)
        Search& q = f.second;
        q.cur = less(q.seen[q.full], q.seen[0]) ? q.full : 0;
      }
      // 2..4 transformations: one at a time
      for (int i = 0; i < maxSingle; i++) {
        std::map<std::string, uint32_t> one = full;
        for (auto& f : S) if (f.second.k >= 2 && f.second.k <= 4) one[f.first] = i < f.second.k ? (1u << i) : 0;
        const BuildResult r = BuildOnce(name, text, o, &one);
        last = r;
        if (!r.ok) continue;
        built.push_back({one, r});
        if (o.report) { std::map<std::string, int> sub; for (auto& c : all.cands) if (c.second >= 2 && c.second <= 4 && i < c.second) sub[c.first] = c.second; track("only bit " + std::to_string(i), r, &one, sub); }
        record(r, one);
      }
      auto bestSeen = [&](Search& q) {                                         // the cheapest mask built so far; a tie keeps the one found first
        uint32_t m = q.order[0];
        for (uint32_t x : q.order) if (less(q.seen[x], q.seen[m])) m = x;
        return m;
      };
      for (auto& f : S) f.second.cur = bestSeen(f.second);
      // then from the best so far: switch one transformation at a time, the cheapest switch is kept while it is cheaper (the combinations
      // that all / none / one at a time do not reach; `kClimbRounds` rounds at most). A function with more than kClimbMax of them is not searched.
      for (int round = 0; round < kClimbRounds; round++) {
        bool moved = false;
        for (int i = 0; i < maxK; i++) {
          std::map<std::string, uint32_t> masks;
          bool need = false;
          for (auto& f : S) {
            Search& q = f.second;
            masks[f.first] = q.cur;
            if (q.k > kClimbMax || i >= q.k || q.seen.count(q.cur ^ (1u << i))) continue;
            masks[f.first] = q.cur ^ (1u << i); need = true;
          }
          if (!need) continue;
          for (auto& c : all.cands) if (!S.count(c.first)) masks[c.first] = full[c.first];
          const BuildResult r = BuildOnce(name, text, o, &masks);
          last = r;
          if (!r.ok) continue;
          built.push_back({masks, r});
          record(r, masks);
          if (o.report) { std::map<std::string, int> sub; for (auto& f : S) if (f.second.k <= kClimbMax && i < f.second.k && masks[f.first] != f.second.cur) sub[f.first] = f.second.k; if (!sub.empty()) track("combination", r, &masks, sub); }
        }
        for (auto& f : S) {
          Search& q = f.second;
          if (q.k > kClimbMax) continue;
          uint32_t b = q.cur; bool found = false;
          for (int i = 0; i < q.k; i++) {
            const uint32_t m = q.cur ^ (1u << i);
            auto it = q.seen.find(m);
            if (it == q.seen.end()) continue;
            if (less(it->second, found ? q.seen[b] : q.seen[q.cur])) { b = m; found = true; }
          }
          if (found) { q.cur = b; moved = true; }
        }
        if (!moved) break;
      }
      for (auto& f : S) chosen[f.first] = f.second.cur;
    } else for (auto& c : all.cands) chosen[c.first] = full[c.first];
    // nothing is rejected or only the whole function: one of the builds above is the answer
    bool isAll = true, isNone = true;
    for (auto& c : all.cands) { if (chosen[c.first] != full[c.first]) isAll = false; if (chosen[c.first] != 0) isNone = false; }
    const Built* hit = nullptr;
    for (auto& b : built) if (b.r.ok && b.m == chosen) { hit = &b; break; }
    if (hit) {                                                                   // the program with the winning masks has been built already
      last = hit->r;
      Diag::messages() = hit->r.diag; Diag::errorCount() = 0;
      if (getenv("ZAZY_CHECK_REUSE")) {                                          // the check that this is safe: make it again, it has to be the same
        const BuildResult again = isAll ? BuildOnce(name, text, o, nullptr) : BuildOnce(name, text, o, &chosen);
        if (again.text != last.text || again.map != last.map || again.diag != last.diag || again.ok != last.ok) { fprintf(stderr, "zazy: internal error: the reused build is not the build that was asked for\n"); abort(); }
      }
    }
    else if (isAll) last = BuildOnce(name, text, o, nullptr);
    else if (isNone) last = BuildOnce(name, text, o, &none);
    else last = BuildOnce(name, text, o, &chosen);
    if (!last.ok) { Diag::flush(); return false; }
  }
  asmOut = last.text;
  if (o.cg.map) *o.cg.map = last.map;
  if (o.report && o.reportOut) {
    Report::Data d = last.rep;                                                 // the final build: what was really generated
    for (auto& c : candCount) {                                                // its speculative transformations come from the build that had all of them
      auto fit = d.fn.find(c.first);
      auto ait = allRep.fn.find(c.first);
      if (fit == d.fn.end() || ait == allRep.fn.end()) continue;
      Report::Fn& F = fit->second;
      F.ev.erase(std::remove_if(F.ev.begin(), F.ev.end(), [](const Report::Event& e) { return e.spec >= 0; }), F.ev.end());
      const std::vector<Report::Variant>& vs = vars[c.first];
      F.variants = vs;
      const uint32_t ch = chosen.count(c.first) ? chosen[c.first] : (c.second >= 32 ? 0xFFFFFFFFu : (1u << c.second) - 1);
      const Report::Variant *vAll = nullptr, *vNone = nullptr;
      for (auto& v : vs) { if (v.name == "all enabled") vAll = &v; else if (v.name == "none enabled") vNone = &v; }
      const bool singles = c.second >= 2 && c.second <= 4;
      for (const Report::Event& e0 : ait->second.ev) {
        if (e0.spec < 0) continue;
        Report::Event e = e0;
        const bool on = e.spec < 32 && (ch >> e.spec & 1);
        e.status = on ? "APPLIED" : "REJECTED";
        const Report::Variant* one = nullptr;
        if (singles) for (auto& v : vs) if (v.name == "only bit " + std::to_string(e.spec)) one = &v;
        const Report::Variant* mine = c.second == 1 ? vAll : one;                // the build that has this transformation and no other
        if (vNone && mine) {
          e.cost = true; e.dT = mine->T - vNone->T; e.dB = mine->B - vNone->B;
          e.how = c.second == 1 ? "the function built with and without it" : "the function built with only this one and with none";
          std::string why;
          if (mine->T < vNone->T) why = "the function is cheaper with it";
          else if (mine->T == vNone->T && mine->B < vNone->B) why = "same time, fewer bytes with it";
          else if (mine->T == vNone->T) why = "no cheaper than the direct access (a tie keeps the direct access)";
          else why = "the function is slower with it";
          if (mine->frame > vNone->frame) why += "; it needs a larger stack frame (" + std::to_string(vNone->frame) + " -> " + std::to_string(mine->frame) + " B): the register allocation found no free register pair for it";
          else if (mine->slots > vNone->slots) why += "; " + std::to_string(mine->slots - vNone->slots) + " more frame slot access(es): the value did not stay in a register";
          else if (mine->T < vNone->T && mine->slots < vNone->slots) why += "; " + std::to_string(vNone->slots - mine->slots) + " frame slot access(es) fewer";
          if (!on && mine->T < vNone->T) why += " on its own, but " + std::string("a combination of transformations that was built and compared is cheaper");
          e.reason = why;
        } else if (vAll && vNone) {
          e.cost = false;
          e.reason = std::to_string(c.second) + " transformations in this function: only all together and none were compared (all: " + std::to_string(vAll->T) + " T / " + std::to_string(vAll->B) + " B, none: " + std::to_string(vNone->T) + " T / " + std::to_string(vNone->B) + " B), so there is no cost per transformation";
        } else e.reason = "the function was not generated in every build: the default (all) was kept";
        F.ev.push_back(e);
      }
      // the function level verdict
      std::string verdict = ch == (c.second >= 32 ? 0xFFFFFFFFu : (1u << c.second) - 1) ? "all enabled" : ch == 0 ? "none enabled" : "";
      for (int i = 0; i < 4 && verdict.empty(); i++) if (ch == (1u << i)) verdict = "only bit " + std::to_string(i);
      for (auto& v : vs) if (verdict.empty() && v.mask == ch) verdict = v.name;
      if (verdict.empty()) verdict = "a combination";
      F.verdict = verdict;
    }
    *o.reportOut = Report::format(d, o.reportFilter, o.cg.optLevel);
  }
  Diag::flush();     // warnings
  return true;
}

};
