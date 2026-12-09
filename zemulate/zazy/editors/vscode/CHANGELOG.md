# 0.3.28
* `static` follows the compiler: a `static` function or global is private to the file that declares it (headers included). It is no longer offered by completion, hover or go to definition from another file, and two files can each have a `static` of the same name. The compiler's error `'name' is static in <file> and can only be used there` shows as a squiggle as usual.

# 0.3.27
* New language features follow the compiler: `volatile`, `inline` (and `static inline`), `union` (also an unnamed `union { }` inside a struct: its members are completed on the struct), bit-fields (`uint8_t a : 3;`) and designated initializers are highlighted, indexed and have hover texts and snippets (`union`, `bitfields`, `desig`, `sinline`, `vport`).
* `used` is a pragma now: `#pragma used` in front of the function (completion, hover, highlighting, `pused` snippet). The old `used` keyword is gone from the grammar.
* `#pragma reg` accepts the shadow bank: `BC'` `DE'` `HL'` (16 bit) and `B'` `C'` `D'` `E'` `H'` `L'` (8 bit); completion, snippet and hover say that an interrupt handler must not use such a variable.
* Setting up `--map` is a compiler option (`zazy.extraArgs`: `["--map", "out.map"]`).

# 0.3.26
* The bundled `zazy.zh` has `malloc(size)`, `free(ptr)` and `minit()` (bindings to `_MALLOC`, `_FREE`, `@MINIT` of MALLOC.z80): completion, hover and go to definition work for them.

# 0.3.25
* `{expression}` in `asm { }`: a `#define` name inside the braces (`LD ({MEMORY_SRAM}), HL`, `LD HL, {MEMORY_SIZE - sizeof(uint16_t)}`) is highlighted like every other use of the macro; the compiler turns the braces into a number.

# 0.3.24
* `#pragma reg IY` / `IYL` / `IYH` (the next global variable lives in that register): highlighted, completed (`preg` snippet too), hover on the pragma says what it does and which variable it applies to, hover on the variable says it lives in a register.

# 0.3.23
* Setting `zazy.dataBase` is empty by default now: the compiler allocates the globals with `_MALLOC` at start-up (`--heap`) instead of writing to a fixed 0x8000. Set it only to get the old fixed address.

# 0.3.22
* Syntax highlighting for `#pragma optimize`: the word `optimize`, the level (`O0`..`O3`, `default`) and `on` / `off` (also the older `push` / `pop` / bare digit) are coloured separately.

# 0.3.21
* The `#pragma optimize` notes are short now: `// @optimized: O2` on each function / statement that has a level from a pragma, `// @optimized: O3 until off` on an `on`, `// @optimized: end` on its `off` (the pragma line of a single `optimize O2` has none, the function below it does). Line numbers moved into the hover.

# 0.3.20
* New spelling of the optimisation pragma (the older `optimize 1` / `optimize push 1` / `optimize pop` still works): `#pragma optimize O2` = the next function / statement, `#pragma optimize O2 on` ... `#pragma optimize O2 off` = everything in between. `off` must have the level of the open `on` (compile error otherwise). Hover, notes, completion and snippets (`popt`, `poptregion`) follow it.

# 0.3.19
* `#pragma optimize`: the CodeLens is gone (too much). The level is now a **comment-style note at the end of the line**, like a git blame annotation, always visible without hovering: `// -O3 until pop (line 59)` on a `push`, `// end of -O3 region` on its `pop`, `// -O3 (region, line 53)` / `// -O1 (pragma, line 12)` on each function or statement that a pragma gives a level, `// -O1 for the next statement` on a single pragma. Hover the note for details. Colour: `zazy.optimizeAnnotation` (follows the CodeLens colour by default). The background tint is now opt-in: `zazy.tintOptimizeLevels` (default off).

# 0.3.18
* `#pragma optimize` (semantics like the compiler: `N` in front of a function or a statement is for that one only, `push N` ... `pop` for everything in between): hover on a function shows `Optimisation: -O1` (and the line of the pragma), hover on the pragma line says what it applies to, a **CodeLens** on the pragma ("-O3 for the next statement (3 lines)") and on every function that has a level of its own, and the code is **tinted** per level (grey -O0, blue -O1, green -O2, orange -O3). Setting `zazy.showOptimizeLevels` (default on) turns the lens and the tint off.

# 0.3.17
* `#pragma optimize N` / `default` / `push N` / `pop` (completion, snippets `popt`, `poptpush`): the functions defined after it are compiled at that optimisation level (0..3), whatever the command line says.

# 0.3.16
* Setting `zazy.optimize` knows `-O3`. Levels: `-O1` small (compact mul/div runtime), `-O2` the same optimiser with the unrolled runtime, `-O3` fastest (loop inversion, shift runs, tail calls).

# 0.3.15
* `if (const uint16_t hit = dir_find(d, name)) return hit;` (a declaration in the `if` condition) is understood: go to definition, find references and rename see the variable in the `if` and its `else`, and it ends after them. The bundled `zazy.zh` is the current one (8 bit `umin8` / `umax8` / `smin8` / `smax8`, 16 bit min / max from `lib/MATH.z80`).

# 0.3.14
* A function (definition, prototype or `extern` binding) with **more than 3 parameters** is underlined on its name while you type: only 3 arguments travel in registers (A/HL, E/DE, C/BC), pass a pointer to a struct instead. Function pointer types and calls are not affected.

# 0.3.13
* A `#define`d name is now coloured where it is **used** (in code and in `#if` / `#ifdef` / `#ifndef` / `#elif` / `#undef`), the same colour as on its `#define` line. It is a semantic token (`macro`, mapped to `entity.name.function.preprocessor.zazy`), the extension turns semantic highlighting on for zazy files. Macros from included headers count too; names inside comments and `asm { }` blocks are left alone.

# 0.3.12
* **Mistakes are underlined while you type.** New built-in syntax check (no compiler needed, 150 ms after the last key): missing `;` (shown on the line that lacks it), unbalanced or crossed `( ) [ ] { }`, unterminated strings, comments and `asm { }` blocks. It only reports what is certainly wrong. Switch off with `zazy.syntaxCheck`.
* `zazy.diagnostics` now defaults to `onType`: the compiler checks a copy of the unsaved buffer 0.7 s after you stop typing (types, undeclared names, ...). The compiler is found in `build/zazy`, `zazy/zazy` or `zazy/build/zazy` of the workspace when `zazy.compilerPath` is not set.
* "expected ';'" from the compiler is shown where the `;` belongs (the end of the previous line), not on the next token.

# 0.3.11
* **F2 rename** and **Shift+F12 find all references**. They follow the scopes: a local, a parameter, a global, a function (prototypes included), a struct field (its declaration included), a struct tag; `{name}` placeholders inside `asm { }` are renamed too. Names declared in `zazy.zh` (bound to asm labels) and keywords are refused with a message. Asm labels such as `_counter` written by hand inside asm are not touched.

# 0.3.10
* Go to definition / completion for names that live in `zazy.zh` (e.g. a `struct` you added there) did nothing when the extension picked a different `zazy.zh` (the copy bundled in the extension has none of your additions). It now also looks in `zazy/lib` and `lib` of every parent folder of the open file before it falls back to the bundled copy.
* New command "zazy: Show which zazy.zh is in use" prints the path that is being indexed. The bundled copy is refreshed to the current `lib/zazy.zh`.

# 0.3.9
* In `asm { }` and `#pragma asm`: `INCLUDE` / `DEFINE` / `UNDEFINE` / `IFDEF` / `IFNDEF` / `ENDIF` / `MACRO` / `ENDM` are coloured like a function name (blue italic); `EQU`, `ORG`, `DB`, `DW`, `DS` stay keywords.

# 0.3.8
* `asm { ... }` blocks use the same colours as `#pragma asm`: `NAME EQU expr` constants, `EQU` and the other directives as keywords, referenced names (`@LABEL`, `PTR_X`) as parameters.

# 0.3.7
* `#pragma asm NAME EQU expr` is coloured like a constant table in a `.z80` file: the name like a function name (italic in most themes), `EQU` as a keyword, names used in the expression as parameters, numbers, `;` comments.

# 0.3.6
* Highlighting: the rest of a `#pragma asm LINE` line is coloured as asm (`EQU`, `DEFINE`, `INCLUDE`, numbers, labels, comments).

# 0.3.5
* Removed `#pragma preinit` (and its snippet); `#pragma asm LINE` and `#pragma define NAME` stay.

# 0.3.4
* `#pragma asm LINE` (compiler: a verbatim asm line in order with the `.z80` includes): highlighting, completion, snippets `pasm` / `pdefine`.

# 0.3.3
* `#pragma define NAME` (compiler: emitted as asm `DEFINE NAME` in order with the `.z80` includes): highlighting, completion after `#`, snippet `pdefine`.

# 0.3.2
* The function qualifier `keep` is now called `used` (highlighting, hover, completion, snippet).

# 0.3.1
* Go to definition now also works **from `.z80` into the C source**: `CALL @add`, `JP MAIN`, `LD HL,(_counter)` and the label of an `asm("@LABEL")` definition jump to the `.zz` / `.zh` function or global (definition first, prototypes after). Works in hand written asm and in the compiler's own output.
* Fix: the list of `.z80` files used for asm label jumps was emptied five seconds after the last save, so `@LABEL` jumps into other files stopped working until the next save. It is now kept and refreshed in the background (and on file create / delete).

# 0.3.0
* `keep` qualifier (highlighting, hover, completion, snippet): the function survives the dead function removal of `-O1` / `-O2`.
* Setting `zazy.optimize` (`-O0` / `-O1` / `-O2`), passed to the compiler.

# 0.2.1
* File icon for `.zz` / `.zh` (a blue bolt in a ring, no background; shown by icon themes that have no icon of their own for the language, e.g. the default Seti) and an extension icon.

# 0.2.0
* stdin bindings (`stdin_get stdin_peek stdin_count stdin_flush stdin_listen`).
* `float_16t` / `float_24t` types (highlighting, hover, completion), float literals (`1.5`, `.5`, `2e3`, `1.0e-2`, suffixes `h` / `f`) are one token.
* Math library names (`sin cos tan atan atan2 exp exp2 log log2 log10 pow sqrt hypot fmod fmin fmax ldexp`, `f24_*`, `f16_*`, integer helpers) are highlighted as library functions; the bundled `zazy.zh` has their bindings.
* Asm blocks: `DEFINE UNDEFINE IFDEF IFNDEF ENDIF` are highlighted as directives.
* Snippets `float24`, `float16`.

# 0.1.1
Fixes.

# 0.1.0
First release: highlighting, completion, definition, hover, signature help, outline, diagnostics.
