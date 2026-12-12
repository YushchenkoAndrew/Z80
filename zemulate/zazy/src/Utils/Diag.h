#pragma once
#include "Utils.h"

namespace Zazy {

/**
 * One place for every error / warning of every stage. Line numbers stored in tokens refer to
 * the preprocessed text, `origins` maps them back to the real file and line.
 */
struct Origin {
  std::string file;
  int32_t line = 0;
};

class Diag {
public:
  static std::vector<Origin>& origins() { static std::vector<Origin> o; return o; }
  static std::vector<std::string>& messages() { static std::vector<std::string> m; return m; }
  static int& errorCount() { static int c = 0; return c; }
  static bool& quiet() { static bool q = false; return q; }
  /** When set, flush() hands the messages to this vector instead of printing them (used by the embedding API). */
  static std::vector<std::string>*& sink() { static std::vector<std::string>* s = nullptr; return s; }

  static void reset() { origins().clear(); messages().clear(); errorCount() = 0; }

  static std::string where(int32_t line, int32_t col) {
    const auto& o = origins();
    if (line >= 1 && line <= (int32_t)o.size()) {
      return o[line - 1].file + ":" + std::to_string(o[line - 1].line) + ":" + std::to_string(col);
    }
    return "line " + std::to_string(line) + ":" + std::to_string(col);
  }

  /** "file.zz:12" (the file's name without its folder) for a line of the preprocessed text, "" when unknown: the --opt-report location */
  static std::string at(int32_t line) {
    const auto& o = origins();
    if (line < 1 || line > (int32_t)o.size()) return "";
    const std::string& f = o[line - 1].file;
    const size_t k = f.find_last_of("/\\");
    return (k == std::string::npos ? f : f.substr(k + 1)) + ":" + std::to_string(o[line - 1].line);
  }

  static void error(int32_t line, int32_t col, const std::string& msg) {
    messages().push_back(where(line, col) + ": error: " + msg);
    errorCount()++;
  }

  static void warning(int32_t line, int32_t col, const std::string& msg) {
    messages().push_back(where(line, col) + ": warning: " + msg);
  }

  static void plain(const std::string& msg) { messages().push_back(msg); }

  static void flush(FILE* out = stderr) {
    for (auto& m : messages()) { if (sink()) sink()->push_back(m); else fprintf(out, "%s\n", m.c_str()); }
    messages().clear();
  }
};
};
