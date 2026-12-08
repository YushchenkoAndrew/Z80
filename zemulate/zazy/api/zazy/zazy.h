#pragma once
/**
 * zazy as a library: the only header an application has to include. It pulls in nothing but the standard library, so zazy's own
 * headers (namespace Utils, `using namespace`, src/Defs.h, include/Typelist.h ...) can never clash with the host program.
 *
 *   #include "zazy/zazy.h"
 *
 *   zazy::Options o;
 *   o.libDir    = "lib/zazy/lib";            // folder with zazy.zh (the bindings of your asm libs)
 *   o.initPath  = "../../lib/INIT.z80";               // how the generated .z80 INCLUDEs your runtime (relative to that .z80)
 *   o.mathPath  = "../../src/lib/Math.z80";
 *   o.floatPath = "../../src/lib/FloatMath.z80";
 *   zazy::Result r = zazy::compileFile("test/hello/hello.zz", o);
 *   for (auto& m : r.messages) fprintf(stderr, "%s:%d:%d: %s: %s\n", m.file.c_str(), m.line, m.col, m.error ? "error" : "warning", m.text.c_str());
 *   if (r.ok) write(r.asmText) to hello.z80 and give it to your assembler.
 *
 * Thread safe: calls are serialised by a mutex (the compiler keeps its diagnostics in static state), so it can run in a task thread.
 */
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace zazy {

struct Options {
  std::string libDir;                        // folder with zazy.zh; empty = do not read it (no stdlib bindings)
  std::vector<std::string> includeDirs;      // like -I
  std::vector<std::pair<std::string, std::string>> defines;   // like -DNAME=VALUE
  bool bare = false;                         // no INIT.z80, own tiny reset code (tests)
  bool comments = true;                      // source lines as comments in the .z80
  bool handMath = false;                     // prefer the routines of Math.z80 over the built in ones
  int  optLevel = 0;                         // like -O0 / -O1 / -O2 / -O3 (functions marked `used` survive dead function removal)
  uint32_t dataBase = 0x8000;                // where global variables live when `heap` is 0
  int      heap = -1;                        // allocate the globals with _MALLOC at start up: -1 = yes unless `bare`, 0 = no (use dataBase), 1 = yes
  std::string initPath  = "lib/INIT.z80";    // INCLUDE path of INIT.z80 written into the output
  std::string mathPath  = "src/lib/Math.z80";
  std::string floatPath = "lib/MATH.z80";
  std::string sourceName;                    // shown in the header of the output (default: the file name)
};

struct Message {
  std::string file;                          // real source file (after INCLUDE), "" if unknown
  int line = 0, col = 0;                     // 1 based, 0 if unknown
  bool error = true;                         // false = warning
  std::string text;                          // the message without the position
  std::string raw;                           // the whole line as the command line compiler prints it
};

struct Result {
  bool ok = false;
  std::string asmText;                       // the .z80 source, valid when ok
  std::vector<Message> messages;             // errors and warnings
};

Result compileFile(const std::string& path, const Options& o = Options());
Result compileText(const std::string& name, const std::string& text, const Options& o = Options());

const char* version();

}
