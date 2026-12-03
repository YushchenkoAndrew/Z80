// Host program that only knows api/zazy/zazy.h. It deliberately defines names that zazy uses internally (namespace Utils, Token,
// Lexer, DEBUG_MODE): nothing of the compiler may leak into this translation unit.
#include "zazy/zazy.h"
#include "zazy/Driver.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#define DEBUG_MODE
namespace Utils { inline bool IsAlpha(char c) { return c == 'x'; } }
struct Token { int host; };
class Lexer { public: int host; };

static int bad = 0;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("  FAIL %s: ", #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

static std::string slurp(const std::string& p) { std::ifstream f(p); std::stringstream s; s << f.rdbuf(); return s.str(); }

int main(int argc, char** argv) {
  const std::string root = argc > 1 ? argv[1] : ".";
  zazy::Options o;
  o.libDir = root + "/lib";
  o.bare = true;                                   // same as the tests: no INIT.z80 needed
  o.includeDirs.push_back(root + "/tests/cases");  // inc/print.zh
  o.sourceName = "x.zz";                           // the header line, so that two compiles of one program are equal

  // 1. a program from memory
  auto r = zazy::compileText("t.zz", "uint8_t g;\nvoid main() { g = 3 + 4; }\n", o);
  CHECK(r.ok, "%zu messages", r.messages.size());
  CHECK(r.asmText.find("MAIN") != std::string::npos || r.asmText.find("main") != std::string::npos, "no entry in the output");

  // 2. the same file through the API and through the file system gives identical text
  auto a = zazy::compileFile(root + "/tests/cases/01_basic.zz", o);
  auto b = zazy::compileText("01_basic.zz", slurp(root + "/tests/cases/01_basic.zz"), o);
  CHECK(a.ok && b.ok, "compile");
  CHECK(a.asmText == b.asmText, "file and text differ");

  // 3. errors come back as data (nothing is printed), with file / line / column
  auto e = zazy::compileText("bad.zz", "void main() {\n  x = 1;\n}\n", o);
  CHECK(!e.ok && e.asmText.empty(), "must fail");
  CHECK(!e.messages.empty() && e.messages[0].error, "no message");
  if (!e.messages.empty()) {
    CHECK(e.messages[0].line == 2, "line %d", e.messages[0].line);
    CHECK(e.messages[0].file == "bad.zz", "file '%s'", e.messages[0].file.c_str());
    CHECK(e.messages[0].text.find('x') != std::string::npos, "text '%s'", e.messages[0].text.c_str());
  }

  // 4. a second compile is not polluted by the first failure, a missing file is an error, not a crash
  auto ok2 = zazy::compileText("t.zz", "void main() { }\n", o);
  CHECK(ok2.ok && ok2.messages.empty(), "state leaked from the failed compile");
  auto nf = zazy::compileFile(root + "/no/such/file.zz", o);
  CHECK(!nf.ok && !nf.messages.empty(), "missing file");

  // 5. paths of the runtime in the output
  zazy::Options init = o; init.bare = false; init.initPath = "../../lib/INIT.z80";
  auto ini = zazy::compileText("t.zz", "void main() { }\n", init);
  CHECK(ini.ok && ini.asmText.find("INCLUDE \"../../lib/INIT.z80\"") != std::string::npos, "initPath not used");

  // 6. several threads at once (the emulator compiles in a task thread)
  std::vector<std::thread> th; std::vector<int> res(8, 0);
  for (int i = 0; i < 8; i++) th.emplace_back([&, i] {
    auto q = zazy::compileText("t.zz", i % 2 ? "void main() { }\n" : "void main() { y = 1; }\n", o);
    res[i] = (q.ok == (i % 2 == 1));
  });
  for (auto& t : th) t.join();
  for (int i = 0; i < 8; i++) CHECK(res[i], "thread %d", i);

  // 7. the driver: .zz -> .z80 next to it, INCLUDE paths relative to the .z80
  {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "zazy-embed-test"; fs::remove_all(tmp); fs::create_directories(tmp / "assets/test/hello"); fs::create_directories(tmp / "assets/lib");
    std::ofstream(tmp / "assets/test/hello/hello.zz") << "void main() { }\n";
    zazy::Project p; p.libDir = root + "/lib";
    p.initFile = (tmp / "assets/lib/INIT.z80").string();
    std::string z80 = zazy::buildToAsm(tmp / "assets/test/hello/hello.zz", p, stderr);
    CHECK(z80 == (tmp / "assets/test/hello/hello.z80").string(), "driver returned '%s'", z80.c_str());
    std::string text = slurp(z80);
    CHECK(text.find("INCLUDE \"../../lib/INIT.z80\"") != std::string::npos, "relative INCLUDE missing");
    auto t1 = fs::last_write_time(z80);
    zazy::buildToAsm(tmp / "assets/test/hello/hello.zz", p, stderr);
    CHECK(fs::last_write_time(z80) == t1, "unchanged output was rewritten");
    std::ofstream(tmp / "assets/test/hello/bad.zz") << "void main() { q = 1; }\n";
    CHECK(zazy::buildToAsm(tmp / "assets/test/hello/bad.zz", p, tmpfile()).empty(), "errors must give an empty path");
    fs::remove_all(tmp);
  }

  printf("embed: %s (%s)\n", bad ? "FAILURES" : "ALL OK", zazy::version());
  return bad ? 1 : 0;
}
