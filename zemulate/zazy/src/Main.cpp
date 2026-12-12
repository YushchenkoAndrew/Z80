#include "Compiler.h"
#include "Repl.h"

using namespace Zazy;

static void usage() {
  printf(
    "zazy - a small C compiler for the Z80 computer\n\n"
    "usage: zazy [options] input.zz\n\n"
    "  -o FILE            write the asm to FILE (default: input with .z80, '-' for stdout)\n"
    "  --bare             no INIT.z80: minimal reset code (RST 10h prints to port 0x00), for tests\n"
    "  --init PATH        INCLUDE path of your INIT.z80 (default \"lib/INIT.z80\")\n"
    "  --data-base ADDR   RAM address of the global variables, no heap: the default (not --bare) is to allocate them\n"
    "                     with _MALLOC when the program starts (@ZZ_INIT), your INIT.z80 must have called @MINIT before SETUP\n"
    "  --heap             allocate the globals with _MALLOC (also with --bare, which then calls @MINIT itself)\n"
    "  --no-comments      do not annotate the asm\n"
    "  -O0 | -O1 | -O2 | -O3  optimisation level (default -O0: code exactly as written)\n"
    "                       -O1  drops functions nothing can reach (mark one `used` to retain it), liveness based clean-up of\n"
    "                            registers / flags / frame slots (unused frames vanish), cheaper expressions, jump threading,\n"
    "                            compact loop mul/div runtime routines: the SMALL level\n"
    "                       -O2  the -O1 optimiser with the unrolled (fast, large) mul/div routines\n"
    "                       -O3  -O2 plus loop inversion, shift runs as RRCA / RLCA + AND, tail calls: the FASTEST level,\n"
    "                            memory is not a concern\n"
    "  --math PATH        INCLUDE path of Math.z80 (default src/lib/Math.z80)\n"
    "  --float-lib PATH   INCLUDE path of MATH.z80 (float_16t / float_24t and integer routines; default lib/MATH.z80)\n"
    "  --hand-math        call @MUL16x8 / @DIV8 / @DIV16x8 of Math.z80 where they are exact (the built in routines are faster)\n"
    "  --map FILE         write a memory report: size of every function (code, frame, stack), the linked runtime routines,\n"
    "                     the address / size of every global, strings, totals ('-' prints it)\n"
    "  --opt-report FILE  explain the optimiser's decisions (what was considered, applied, rejected, skipped, and why, with the cost model's\n"
    "                     estimates; '-' = stderr). Off by default, the assembly is the same with it on\n"
    "  --time-report FILE  where the compile time goes (preprocess, parse, semantic, codegen, each optimiser pass, the cost model, the\n"
    "                     profitability builds); FILE - = stderr. Wall clock, inclusive; the output asm does not change\n"
    "  --opt-report-fn F  only the function F (repeatable)\n"
    "  --opt-report-only C[,C...]  only these parts: inline promote walk block eqloop switch arith clone passes builds\n"
    "  --spec all|none|F=MASK[,F=MASK]  force the speculative -O3 transformations (global promotion, walking pointers) instead of comparing\n"
    "                     builds: all, none, or per function a bit mask (bit i = its i-th transformation). For measuring, not for normal use\n"
    "  --no-stdlib        do not read zazy.zh (bindings of the hand written routines)\n"
    "  --lib DIR          folder of zazy.zh (default: $ZAZY_LIB, <exe>/lib, <exe>/../lib, ./lib). When given, the INCLUDEs of\n"
    "                     DIR/MATH.z80 (and DIR/INIT.z80, DIR/Math.z80 if they exist) are written relative to the output file,\n"
    "                     unless --init / --float-lib / --math say otherwise\n"
    "  -I DIR             #include search folder\n"
    "  -D NAME[=VALUE]    define a macro\n"
    "  --tokens | --ast   dump tokens / typed tree\n"
    "  --repl             interactive shell\n");
}

static std::string findLib(const char* argv0, const std::string& given) {
  namespace fs = std::filesystem;
  std::vector<fs::path> c;
  if (!given.empty()) c.push_back(given);
  if (const char* e = getenv("ZAZY_LIB")) c.push_back(e);
  std::error_code ec;
  // Where is the executable? /proc/self/exe is exact (works when started through PATH, where argv[0] is just "zazy" and a
  // relative lookup would land in the current folder); argv[0] is only the fallback. Symlinks are resolved.
  fs::path exe = fs::read_symlink("/proc/self/exe", ec);
  if (ec || exe.empty()) { ec.clear(); exe = fs::path(argv0); }
  exe = fs::weakly_canonical(exe, ec).parent_path();
  c.push_back(exe / "lib"); c.push_back(exe / ".." / "lib"); c.push_back(exe / ".." / "share" / "zazy" / "lib"); c.push_back("lib");
  for (auto& p : c) if (fs::exists(p / "zazy.zh", ec)) return p.string();
  return "";
}

int main(int argc, char** argv) {
  CompileOptions o;
  std::string input, output, libDir;
  std::string mapPath, mapText, reportPath, reportText, timePath;
  bool repl = false, lib = true, dataBaseGiven = false, setInit = false, setMath = false, setFloat = false;

  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto need = [&](const char* what) -> std::string {
      if (i + 1 >= argc) { fprintf(stderr, "zazy: %s needs a value\n", what); exit(2); }
      return argv[++i];
    };
    if (a == "-h" || a == "--help") { usage(); return 0; }
    else if (a == "-o") output = need("-o");
    else if (a == "--bare") o.cg.bare = true;
    else if (a == "--init") { o.cg.initPath = need("--init"); setInit = true; }
    else if (a == "--math") { o.cg.mathPath = need("--math"); setMath = true; }
    else if (a == "--float-lib") { o.cg.floatPath = need("--float-lib"); setFloat = true; }
    else if (a == "--hand-math") o.cg.handMath = true;
    else if (a == "--data-base") { o.cg.dataBase = (uint32_t)strtoul(need("--data-base").c_str(), nullptr, 0); dataBaseGiven = true; if (o.cg.heap == -1) o.cg.heap = 0; }
    else if (a == "--heap") o.cg.heap = 1;
    else if (a == "--no-comments") o.cg.comments = false;
    else if (a == "--map") { mapPath = need("--map"); o.cg.map = &mapText; }
    else if (a == "-O0" || a == "-O1" || a == "-O2" || a == "-O3") o.cg.optLevel = a[2] - '0';
    else if (a == "-O") o.cg.optLevel = 1;
    else if (a == "--opt-report") { reportPath = need("--opt-report"); o.report = true; o.reportOut = &reportText; }
    else if (a == "--spec") o.specMode = need("--spec");
    else if (a == "--time-report") { timePath = need("--time-report"); Timing::st().enabled = true; }
    else if (a == "--opt-report-fn") o.reportFilter.fns.push_back(need("--opt-report-fn"));
    else if (a == "--opt-report-only") {
      std::string l = need("--opt-report-only");
      for (size_t q = 0; q <= l.size();) { size_t c = l.find(',', q); if (c == std::string::npos) c = l.size(); if (c > q) o.reportFilter.cats.push_back(l.substr(q, c - q)); q = c + 1; }
    }
    else if (a == "--no-stdlib") lib = false;
    else if (a == "--lib") libDir = need("--lib");
    else if (a == "--tokens") o.dumpTokens = true;
    else if (a == "--ast") o.dumpAst = true;
    else if (a == "--repl") repl = true;
    else if (a == "-I") o.includeDirs.push_back(need("-I"));
    else if (a.compare(0, 2, "-I") == 0) o.includeDirs.push_back(a.substr(2));
    else if (a == "-D" || a.compare(0, 2, "-D") == 0) {
      std::string d = a == "-D" ? need("-D") : a.substr(2);
      auto eq = d.find('=');
      o.defines.push_back(eq == std::string::npos ? std::make_pair(d, std::string("1")) : std::make_pair(d.substr(0, eq), d.substr(eq + 1)));
    }
    else if (!a.empty() && a[0] == '-' && a != "-") { fprintf(stderr, "zazy: unknown option %s\n", a.c_str()); usage(); return 2; }
    else input = a;
  }
  if (dataBaseGiven && o.cg.heap == 1) { fprintf(stderr, "zazy: --heap and --data-base exclude each other\n"); return 2; }

  // `--lib DIR` also says where the library files are: the INCLUDEs written into the output point there unless
  // --init / --float-lib / --math name them. MATH.z80 always (it ships with zazy), INIT.z80 and Math.z80 when DIR has them.
  // The assembler looks an INCLUDE up from the folder of the .z80 that holds it, so a relative DIR is written relative
  // to the output file: --lib zazy/lib with assets/zazy/main.zz gives "../../zazy/lib/MATH.z80". An absolute DIR stays absolute.
  if (!libDir.empty()) {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::string shown = libDir;
    if (!fs::path(libDir).is_absolute() && !input.empty() && output != "-") {
      fs::path outFile = output.empty() ? fs::path(input).replace_extension(".z80") : fs::path(output);
      fs::path outDir = fs::weakly_canonical(outFile.parent_path().empty() ? fs::path(".") : outFile.parent_path(), ec);
      fs::path rel = ec ? fs::path() : fs::relative(fs::weakly_canonical(libDir, ec), outDir, ec);
      if (!ec && !rel.empty()) shown = rel.generic_string();
    }
    auto in = [&](const char* name) { return (fs::path(shown) / name).generic_string(); };
    auto onDisk = [&](const char* name) { return fs::exists(fs::path(libDir) / name, ec); };
    if (!setFloat) o.cg.floatPath = in("MATH.z80");
    if (!setInit && onDisk("INIT.z80")) o.cg.initPath = in("INIT.z80");
    if (!setMath && onDisk("Math.z80")) o.cg.mathPath = in("Math.z80");
  }

  o.stdlib = lib;
  if (lib) {
    o.libDir = findLib(argv[0], libDir);
    if (o.libDir.empty()) { fprintf(stderr, "zazy: cannot find zazy.zh, use --lib DIR or --no-stdlib\n"); return 2; }
  }

  if (repl) { Repl(o).run(); return 0; }
  if (input.empty()) { usage(); return 2; }

  o.cg.source = std::filesystem::path(input).filename().string();
  std::string asmText;
  if (!Compile(input, nullptr, o, asmText)) return 1;

  if (output.empty()) output = std::filesystem::path(input).replace_extension(".z80").string();
  if (output == "-") printf("%s", asmText.c_str());
  else {
    std::ofstream f(output);
    if (!f) { fprintf(stderr, "zazy: cannot write %s\n", output.c_str()); return 1; }
    f << asmText;
  }
  if (!timePath.empty()) {
    const std::string t = Timing::format("compile");
    if (timePath == "-") fprintf(stderr, "%s", t.c_str());
    else { std::ofstream r(timePath); if (!r) { fprintf(stderr, "zazy: cannot write %s\n", timePath.c_str()); return 1; } r << t; }
  }
  if (o.report) {
    if (reportPath == "-") fprintf(stderr, "%s", reportText.c_str());
    else {
      std::ofstream r(reportPath);
      if (!r) { fprintf(stderr, "zazy: cannot write %s\n", reportPath.c_str()); return 1; }
      r << reportText;
    }
  }
  if (!mapPath.empty()) {
    if (mapPath == "-") printf("%s", mapText.c_str());
    else {
      std::ofstream m(mapPath);
      if (!m) { fprintf(stderr, "zazy: cannot write %s\n", mapPath.c_str()); return 1; }
      m << mapText;
    }
  }
  return 0;
}
