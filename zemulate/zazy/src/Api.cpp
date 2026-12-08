// The embedding API of zazy (api/zazy/zazy.h). Compiled once into libzazy.a, together with src/Lexer/Lexer.cpp.
#include "../api/zazy/zazy.h"
#include "Compiler.h"
#include <mutex>

namespace zazy {

namespace {

std::mutex& gate() { static std::mutex m; return m; }

Message parse(const std::string& raw) {
  Message m; m.raw = raw; m.text = raw;
  size_t k = raw.find(": error: "), len = 9;
  if (k == std::string::npos) { k = raw.find(": warning: "); len = 11; m.error = false; }
  if (k == std::string::npos) { m.error = true; return m; }          // free text (internal errors)
  m.text = raw.substr(k + len);
  std::string pos = raw.substr(0, k);                                // file:line:col, or "line N:C"
  size_t c2 = pos.rfind(':'); if (c2 == std::string::npos) return m;
  size_t c1 = pos.rfind(':', c2 - 1); if (c1 == std::string::npos || c1 == 0) return m;
  try { m.col = std::stoi(pos.substr(c2 + 1)); m.line = std::stoi(pos.substr(c1 + 1, c2 - c1 - 1)); } catch (...) { return m; }
  m.file = pos.substr(0, c1);
  return m;
}

Result run(const std::string& name, const std::string* text, const Options& o) {
  std::lock_guard<std::mutex> lock(gate());
  Zazy::CompileOptions c;
  c.stdlib = !o.libDir.empty(); c.libDir = o.libDir;
  c.includeDirs = o.includeDirs; c.defines = o.defines;
  c.cg.bare = o.bare; c.cg.comments = o.comments; c.cg.handMath = o.handMath; c.cg.optLevel = o.optLevel; c.cg.dataBase = o.dataBase; c.cg.heap = o.heap;
  c.cg.initPath = o.initPath; c.cg.mathPath = o.mathPath; c.cg.floatPath = o.floatPath;
  c.cg.source = o.sourceName.empty() ? std::filesystem::path(name).filename().string() : o.sourceName;

  Result r;
  std::vector<std::string> lines;
  Zazy::Diag::sink() = &lines;
  try { r.ok = Zazy::Compile(name, text, c, r.asmText); }
  catch (std::exception& e) { lines.push_back(std::string("internal error: ") + e.what()); r.ok = false; }
  Zazy::Diag::sink() = nullptr;
  Zazy::Diag::messages().clear();
  if (!r.ok) r.asmText.clear();
  for (auto& l : lines) r.messages.push_back(parse(l));
  return r;
}

}

Result compileFile(const std::string& path, const Options& o) { return run(path, nullptr, o); }
Result compileText(const std::string& name, const std::string& text, const Options& o) { return run(name, &text, o); }
const char* version() { return "zazy 0.3"; }

}
