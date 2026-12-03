#pragma once
/**
 * The glue every host program needs: ".zz file in, .z80 file next to it out", with the INCLUDE paths of your asm runtime computed
 * relative to that .z80 file (your assembler resolves INCLUDE relative to the file that contains it). Header only, needs zazy.h.
 *
 *   zazy::Project p;
 *   p.libDir    = "lib/zazy/lib";     // zazy.zh
 *   p.initFile  = "assets/lib/INIT.z80";      // all of these are paths as seen from the program's working directory
 *   p.mathFile  = "assets/src/lib/Math.z80";
 *   p.floatFile = "assets/src/lib/FloatMath.z80";   // a copy of zazy/lib/MATH.z80
 *   std::string z80 = zazy::buildToAsm("assets/test/hello/hello.zz", p);   // "" on errors (they are printed to `log`)
 */
#include "zazy.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace zazy {

struct Project {
  std::string libDir;                          // folder with zazy.zh
  std::string initFile, mathFile, floatFile;   // your asm runtime, "" = leave zazy's default
  std::vector<std::string> includeDirs;        // extra folders for #include "x.zh"
  bool comments = true;
};

inline std::string buildToAsm(const std::filesystem::path& zz, const Project& p, FILE* log = stdout) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path dir = fs::absolute(zz, ec).parent_path();
  auto rel = [&](const std::string& f, const std::string& dflt) {          // INCLUDE path as seen from the generated file
    if (f.empty()) return dflt;
    return fs::relative(fs::absolute(f, ec), dir, ec).generic_string();
  };

  Options o;
  o.libDir = p.libDir; o.includeDirs = p.includeDirs; o.comments = p.comments;
  o.includeDirs.push_back(dir.string());                                   // #include "inc/x.zh" next to the source
  o.initPath = rel(p.initFile, o.initPath); o.mathPath = rel(p.mathFile, o.mathPath); o.floatPath = rel(p.floatFile, o.floatPath);

  Result r = compileFile(zz.string(), o);
  for (auto& m : r.messages) fprintf(log, "%s\n", m.raw.c_str());
  if (!r.ok) return "";

  fs::path out = zz; out.replace_extension(".z80");
  { std::ifstream in(out); std::stringstream old; old << in.rdbuf(); if (in && old.str() == r.asmText) return out.string(); }   // unchanged: keep the timestamp
  std::ofstream f(out);
  if (!f) { fprintf(log, "zazy: cannot write %s\n", out.string().c_str()); return ""; }
  f << r.asmText;
  return out.string();
}

}
