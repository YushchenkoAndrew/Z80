#pragma once
#include <chrono>
#include <cstdio>
#include <map>
#include <string>

namespace Zazy {
namespace Timing {

/** --time-report: where the compile time goes. A Scope adds the time between its construction and destruction to the entry with its path
 *  ("compile/build/codegen"): the names of the scopes it is inside of; the time of a path is part of the time of the path above it (inclusive times). Off (the default) a Scope
 *  costs one test of a flag, nothing is read from the clock and the compiler's output does not change. Single threaded, like the compiler. */
struct Entry { long long ns = 0; long calls = 0; };
struct State { bool enabled = false; std::string cur; std::map<std::string, Entry> e; };
inline State& st() { static State s; return s; }
inline bool on() { return st().enabled; }

struct Scope {                                  // nested scopes make the path: Scope("a") around Scope("b") adds to "a" and to "a/b"
  size_t keep = 0;
  std::chrono::steady_clock::time_point t0;
  explicit Scope(const char* name) {
    if (!on()) return;
    std::string& c = st().cur;
    keep = c.size();
    if (!c.empty()) c += "/";
    c += name;
    t0 = std::chrono::steady_clock::now();
  }
  ~Scope() {
    if (!on()) return;
    const auto t1 = std::chrono::steady_clock::now();
    std::string& c = st().cur;
    Entry& x = st().e[c];
    x.ns += std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
    x.calls++;
    c.resize(keep);
  }
  Scope(const Scope&) = delete; Scope& operator=(const Scope&) = delete;
};

/** One line per path, indented by depth, in path order (an outer path sorts before what is inside it): inclusive ms, share of `total`, calls, and the
 *  time of the entry that is not in any entry directly below it ("self"). */
inline std::string format(const std::string& totalPath) {
  std::string out = "zazy compile time (inclusive, wall clock; an entry's `self` is what is not in the entries directly under it)\n";
  const State& s = st();
  auto it = s.e.find(totalPath);
  const double total = it == s.e.end() ? 0 : it->second.ns / 1e6;
  char buf[256];
  snprintf(buf, sizeof buf, "  %-44s %9s %7s %8s %10s\n", "phase", "ms", "share", "calls", "self ms");
  out += buf;
  for (auto& kv : s.e) {
    int depth = 0;
    for (char c : kv.first) depth += c == '/';
    double kids = 0;
    for (auto& k : s.e) if (k.first.size() > kv.first.size() + 1 && k.first.compare(0, kv.first.size(), kv.first) == 0 && k.first[kv.first.size()] == '/' && k.first.find('/', kv.first.size() + 1) == std::string::npos) kids += k.second.ns / 1e6;
    const std::string leaf = kv.first.substr(kv.first.rfind('/') == std::string::npos ? 0 : kv.first.rfind('/') + 1);
    const double ms = kv.second.ns / 1e6;
    std::string name = std::string(depth * 2, ' ') + leaf;
    snprintf(buf, sizeof buf, "  %-44s %9.3f %6.1f%% %8ld %10.3f\n", name.c_str(), ms, total > 0 ? 100 * ms / total : 0.0, kv.second.calls, ms - kids);
    out += buf;
  }
  return out;
}

}  // namespace Timing
}  // namespace Zazy
