#pragma once
/**
 * Optimisation report (--opt-report): what the optimiser considered, did, and refused, and what the cost model says about it.
 *
 * The passes call Report::event() at the places where they decide something; nothing is inferred from the assembly afterwards.
 * Everything here is a no-op unless the report was asked for (Report::on()), so a normal compile does no extra work and its output
 * is the same as without this file.
 *
 * Numbers are *estimates* of the compiler's own cost model (Opt::tstates / Opt::bytesOf, loops weighted x8 per level, at most two levels),
 * never measured run times. A decision that has no reliable cost difference says so ("not measured") instead of making one up.
 */
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <cstdio>
#include <cstdint>

namespace Zazy {
namespace Report {

struct Event {
  std::string cat;          // promote walk block eqloop inline clone switch ...
  std::string status;       // APPLIED, REJECTED (the cost said no), SKIPPED (not possible / not allowed here), CONSIDERED (resolved by the profitability builds)
  std::string subject;      // what it is about: "counter, total", "A[i] = B[i]", "call to f"
  std::string reason;       // why
  std::string at;           // file:line of the construct
  bool cost = false;        // dT / dB are an estimate of the change this decision made
  int dT = 0, dB = 0;
  std::string how;          // how the numbers were obtained ("function built with and without")
  int spec = -1;            // index of the speculative transformation in its function (see Semantic::specAllowed)
};

struct Pass { int n = 0; long dT = 0, dB = 0; };

/** the profitability builds of one function (Compile in Compiler.h) */
struct Variant { std::string name; int T = 0, B = 0, frame = 0, slots = 0; uint32_t mask = 0; };

struct Fn {
  std::string label, name;
  int level = 0;
  std::string at;
  bool measured = false;
  int origB = 0, origT = 0, origT1 = 0;      // before the optimiser's clean-up passes: bytes, loop weighted T, T of one pass through every instruction
  int finB = 0, finT = 0, finT1 = 0;         // the finished function
  int frame0 = 0, frame = 0;                  // stack frame before / after
  int slots = 0;                              // instructions that still touch a frame slot (IX+d) in the finished code
  std::vector<Event> ev;
  std::vector<std::pair<std::string, Pass>> pass;   // clean-up passes in the order they first fired
  std::vector<Variant> variants;
  std::string verdict;
};

struct Data {
  std::vector<std::string> order;            // functions in the order the code generator finished them
  std::map<std::string, Fn> fn;
};

struct State {
  bool enabled = false;
  Data* cur = nullptr;
  bool attribute = false;                    // Opt::run records which pass changed what (only for the function's own clean-up, not for clones)
  std::string curFn;                         // label of the function being worked on
};
inline State& st() { static State s; return s; }
inline bool on() { return st().enabled && st().cur != nullptr; }

inline Fn& fnOf(const std::string& label) {
  Data& d = *st().cur;
  auto it = d.fn.find(label);
  if (it == d.fn.end()) { it = d.fn.emplace(label, Fn()).first; it->second.label = label; }
  return it->second;
}
inline void event(const std::string& label, Event e) {
  if (!on() || label.empty()) return;
  fnOf(label).ev.push_back(std::move(e));
}
inline void pass(const std::string& name, long dT, long dB) {
  if (!on() || !st().attribute || st().curFn.empty()) return;
  Fn& f = fnOf(st().curFn);
  for (auto& p : f.pass) if (p.first == name) { p.second.n++; p.second.dT += dT; p.second.dB += dB; return; }
  Pass p; p.n = 1; p.dT = dT; p.dB = dB;
  f.pass.push_back({name, p});
}

/** which functions and categories to print */
struct Filter {
  std::vector<std::string> fns, cats;
  bool fnOk(const std::string& name, const std::string& label) const {
    if (fns.empty()) return true;
    for (auto& f : fns) if (f == name || f == label || "@" + f == label) return true;
    return false;
  }
  bool catOk(const std::string& c) const { return cats.empty() || std::find(cats.begin(), cats.end(), c) != cats.end(); }
};

inline std::string sign(long v) { return (v > 0 ? "+" : "") + std::to_string(v); }

inline const char* catTitle(const std::string& c) {
  if (c == "promote") return "Global promotion";
  if (c == "walk") return "Pointer walking";
  if (c == "block") return "Block operation (LDIR)";
  if (c == "eqloop") return "16 bit counter test";
  if (c == "inline") return "Inline expansion";
  if (c == "clone") return "Constant-argument copy";
  if (c == "switch") return "Switch";
  if (c == "arith") return "Multiplication by a constant";
  return c.c_str();
}
inline const std::vector<std::string>& catOrder() {
  static const std::vector<std::string> o = {"inline", "promote", "walk", "block", "eqloop", "switch", "arith", "clone"};
  return o;
}

inline std::string num(long v, const char* unit) { return sign(v) + " " + unit; }

/** The text of the report. Deterministic: functions in the order the code was generated, categories in a fixed order, decisions in the order they were made. */
inline std::string format(const Data& d, const Filter& f, int optLevel) {
  std::string out;
  out += "zazy optimisation report (-O" + std::to_string(optLevel) + ")\n";
  out += "  T = T-states of the compiler's cost model (Opt::tstates, a conditional jump counts as half taken), loop weighted: x8 per loop level, two levels at most.\n";
  out += "  These are estimates for comparing code, not measured run times. B = bytes of code.\n";
  bool any = false;
  std::vector<std::string> labels = d.order;                     // the functions that have code first, then the ones that only have decisions (no code was generated: nothing reaches them, or every call was expanded)
  for (auto& kv : d.fn) if (!kv.second.measured && !kv.second.ev.empty()) labels.push_back(kv.first);
  for (const std::string& label : labels) {
    auto it = d.fn.find(label);
    if (it == d.fn.end()) continue;
    const Fn& fn = it->second;
    const std::string shown = fn.name.empty() ? (label[0] == '@' ? label.substr(1) : label) : fn.name;
    if (!f.fnOk(shown, label)) continue;
    any = true;
    if (!fn.measured) out += "\nFunction: " + shown + "  (" + label + ")  - no code generated for it (nothing reaches it, or every call was expanded)\n";
    else out += "\nFunction: " + fn.name + "  (" + label + ", -O" + std::to_string(fn.level) + (fn.at.empty() ? "" : ", " + fn.at) + ")\n";
    auto row = [&](const char* name, long a, long b, const char* unit) {
      char buf[160];
      snprintf(buf, sizeof buf, "  %-30s %6ld -> %-6ld %s", name, a, b, unit);
      out += buf; out += "  (" + sign(b - a) + ")\n";
    };
    if (fn.measured) {
      out += "  Before / after the optimiser's clean-up passes:\n";
      row("code size", fn.origB, fn.finB, "B");
      row("estimated T, loop weighted", fn.origT, fn.finT, "T");
      row("estimated T, one pass", fn.origT1, fn.finT1, "T");
      { char buf[160]; snprintf(buf, sizeof buf, "  %-30s %6d -> %-6d B   (frame slots still in use: %d)\n", "stack frame", fn.frame0, fn.frame, fn.slots); out += buf; }
    }
    // decisions, by category
    std::vector<std::string> cats = catOrder();
    for (const Event& e : fn.ev) if (std::find(cats.begin(), cats.end(), e.cat) == cats.end()) cats.push_back(e.cat);
    for (const std::string& c : cats) {
      if (!f.catOk(c)) continue;
      std::vector<const Event*> evs;
      for (const Event& e : fn.ev) if (e.cat == c) evs.push_back(&e);
      if (evs.empty()) continue;
      out += std::string("  ") + catTitle(c) + ":\n";
      std::vector<bool> done(evs.size(), false);
      for (size_t i = 0; i < evs.size(); i++) {
        if (done[i]) continue;
        const Event& e = *evs[i];
        int n = 1;
        if (e.spec < 0) for (size_t j = i + 1; j < evs.size(); j++) if (!done[j] && evs[j]->spec < 0 && evs[j]->status == e.status && evs[j]->subject == e.subject && evs[j]->reason == e.reason) { done[j] = true; n++; }
        out += "    " + e.subject + (e.at.empty() ? "" : "   [" + e.at + "]") + (e.spec >= 0 ? "   (--spec bit " + std::to_string(e.spec) + ")" : "") + (n > 1 ? "   x" + std::to_string(n) : "") + "\n";
        out += "      " + e.status + (e.reason.empty() ? "" : ": " + e.reason) + "\n";
        if (e.cost) out += "      estimated: " + num(e.dT, "T") + ", " + num(e.dB, "B") + (e.how.empty() ? "" : "   (" + e.how + ")") + "\n";
        else if (e.status == "APPLIED" || e.status == "REJECTED") out += "      estimated: not measured at this decision\n";
      }
    }
    if (f.catOk("passes") && !fn.pass.empty()) {
      out += "  Clean-up passes (each change measured when it happened; a pass sees what the earlier ones left):\n";
      for (auto& p : fn.pass) {
        char buf[200];
        snprintf(buf, sizeof buf, "    %-26s %4d change%s  %s, %s\n", p.first.c_str(), p.second.n, p.second.n == 1 ? " " : "s", num(p.second.dT, "T").c_str(), num(p.second.dB, "B").c_str());
        out += buf;
      }
    }
    if (f.catOk("builds") && !fn.variants.empty()) {
      out += "  Profitability builds (the function built with different transformations; estimated T loop weighted, B, frame bytes, frame slot accesses):\n";
      for (const Variant& v : fn.variants) {
        char buf[200];
        snprintf(buf, sizeof buf, "    %-22s %7d T %6d B   frame %-3d slots %-3d%s\n", v.name.c_str(), v.T, v.B, v.frame, v.slots, v.name == fn.verdict ? "   <- chosen" : "");
        out += buf;
      }
    }
  }
  if (!any) out += "\n(no function matches)\n";
  return out;
}

}  // namespace Report
}  // namespace Zazy
