// How the emulator's App::Compile (src/main.cpp) changes. Only this function and one #include are new.
//
//   #include "zazy/Driver.h"                       // + the include path  -I lib/zazy/api  (NOT -I lib/zazy)
//
//   Config.lua:
//     ZAZY_LIB   = "lib/zazy/lib"          -- folder with zazy.zh
//     ZAZY_INIT  = "assets/lib/INIT.z80"           -- your asm runtime, as seen from the emulator's working directory
//     ZAZY_MATH  = "assets/src/lib/Math.z80"
//     ZAZY_FLOAT = "assets/src/lib/FloatMath.z80"  -- copy of zazy/lib/MATH.z80
//
bool Compile(std::string filepath) {
  if (!filepath.size()) return false;

  // hello.zz -> hello.z80 (next to it), then everything below works on the .z80 exactly as before
  if (std::filesystem::path(filepath).extension() == ".zz") {
    zazy::Project p;
    p.libDir    = std::string(lua.GetOr("ZAZY_LIB",   "lib/zazy/lib"));
    p.initFile  = std::string(lua.GetOr("ZAZY_INIT",  ""));
    p.mathFile  = std::string(lua.GetOr("ZAZY_MATH",  ""));
    p.floatFile = std::string(lua.GetOr("ZAZY_FLOAT", ""));

    filepath = zazy::buildToAsm(filepath, p);          // errors are printed, "" = failed
    if (filepath.empty()) return false;
  }

  const auto& errors = Registry::Interpreter->load(filepath).scan();
  if (!errors.size()) return Registry::Interpreter->save(std::filesystem::path(filepath).replace_extension("bin"));

  for (auto& msg : errors) printf("%s", msg.c_str());
  return false;
}
