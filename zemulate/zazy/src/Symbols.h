#pragma once
#include <set>
#include "Parser/AST.h"
#include "Parser/Clone.h"

namespace Zazy {

struct FuncInfo;

struct Symbol {
  enum Kind { GLOBAL, LOCAL, PARAM, FUNC };

  Kind kind = GLOBAL;
  std::string name;
  Type* type = nullptr;
  std::string label;            // asm name of globals, statics and functions
  int off = 0;                  // LOCAL / PARAM: address is IX+off
  bool isConst = false;         // read only object (ROM when initialised)
  bool hasAddr = false;         // __at(addr)
  std::string reg;              // #pragma reg: the register that holds the variable (IY, IYH, IYL), empty = RAM
  uint32_t addr = 0;
  bool isExtern = false;
  bool isVolatile = false;      // `volatile`: every access really happens, nothing is cached or dropped
  bool used = false;
  Decl::Var* var = nullptr;
  FuncInfo* fn = nullptr;
  bool fileStatic = false;      // `static` at file scope: only the file that declares it can name it
  std::string file;             // the file that declares it
};

struct FuncInfo {
  std::string name;
  std::string label;            // SETUP / MAIN / @name / bound routine
  Decl::Func* decl = nullptr;
  Type* type = nullptr;
  Type* ret = nullptr;
  std::vector<Symbol*> params;
  int frame = 0;                // bytes addressed through IX
  bool defined = false;
  bool used = false;
  bool isStatic = false;
  bool isNaked = false;
  bool isUsedMark = false;          // `used` marker: survives dead function removal
  bool rootRef = false;         // referenced from outside any function (global initialiser, head asm)
  std::set<FuncInfo*> callees;  // functions referenced from the body
  bool isInterrupt = false;
  bool hasCalls = false;
  uint32_t clobber = 0;         // registers its code may destroy (A B C D E H L = bits 0..6, IY = bit 13), valid when clobKnown
  bool clobKnown = false;       //   set once its code is final; a caller generated earlier (recursion) assumes everything
  bool usesShadow = false;      // touches a variable in a shadow register (#pragma reg BC' ...)
  Symbol* sym = nullptr;
  std::string file;             // the file the function is written in
  std::string tag;              // "_s<n>" when another symbol of the program has its name (file private statics): added to the labels of its own statics
  std::vector<std::string> labels;      // goto labels
  // `inline`: the body as one expression (copied before Semantic runs over it), expanded at the calls; null = a normal function
  expr_t inlineBody;
  std::vector<std::string> inlineParams;
  bool inlineVoid = false;
  bool inlineAuto = false;      // -O3 chose it (a small leaf): it keeps a stand-alone copy and is expanded only into code at -O3
};

};
