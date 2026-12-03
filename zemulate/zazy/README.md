# zazy

A small C compiler for your Z80 computer. It reads a C-like language and writes a `.z80` file in
the dialect of your own assembler (`@LABEL:`, `JR cc, label-$`, `INCLUDE`, ...), plugged into
your `INIT.z80`. The output is meant to read like something you wrote by hand: same register
conventions, `RST 0x10` for characters, your routines for the console and LCD, and every
function keeps its `func name(...) -> type;` header comment.

```
 foo.zz --> Preprocessor --> Lexer/Parser --> Sema (types, folding) --> CodeGen --> foo.z80
           #include #define      AST            width rules, lowering      peephole + JR/JP relaxation
```

## Build and use

```
make                       # builds ./zazy and tools/z80run (a tiny headless Z80 used by the tests)
./zazy -o hello.z80 hello.zz                       # normal mode: INCLUDEs your INIT.z80
./zazy --bare -o t.z80 t.zz                        # test mode: own reset code, RST 0x10 -> OUT (0x00),A
```

| option | meaning |
|---|---|
| `--init PATH` | `INCLUDE` path of your `INIT.z80` (default `lib/INIT.z80`, relative to where the *assembler* runs) |
| `--math PATH` | `INCLUDE` path of `Math.z80` (default `src/lib/Math.z80`), added automatically when the code calls `@MUL16x8` / `@DIV8` / `@DIV16x8` (only with `--hand-math`) |
| `--hand-math` | call your `@MUL16x8` / `@DIV8` / `@DIV16x8` where they are exact, instead of the built in (faster) routines |
| `--data-base ADDR` | RAM address of the globals (default `0x8000`, SRAM) |
| `--no-comments` | plain asm without the explanatory comments |
| `--no-stdlib` | do not read `lib/zazy.zh` |
| `-I DIR`, `-D NAME=VAL` | include folder, macro |
| `--tokens`, `--ast`, `--repl` | debugging aids |

`lib/zazy.zh` (read automatically) holds the `extern` bindings to your routines: `putc`, `puts`,
`lcd_init`, `lcd_putc`, `bin_bcd`, `hex_display`, `event_push`, `inb`, `outb`, ... Add your own the same way.

### How a program meets `INIT.z80`

* `void setup()` becomes `SETUP`, `void main()` becomes `MAIN` (your event loop re-runs it).
* When there are globals, `SETUP` starts with `CALL @ZZ_INIT`: it zeroes the bss and copies the
  initial values (kept in ROM) to SRAM with `LDIR`. If you write no `setup()`, a stub is emitted.
* `INIT.z80` includes ASCII, DEFS, LCD, TIMER and EVENT_LOOP itself (all include-guarded), but it needs a few hooks and the
  libraries the *program* calls (`@HEX`/`@REVERSE` live in HEX.z80, `@PRINT` in Utils, `@STR_PRINT` in String, `@BIN_BCD`/`@BCD_BIN` in Adapter); put them once in an asm file and
  `#include "app.z80"` it (see `examples/hello_lcd/app.z80`). `#include "x.z80"` is passed through
  to the output as `INCLUDE "x.z80"`, `#include "x.zh"` is a normal zazy header.

## The language

C, reduced to what is useful here.

* Types: `void uint8_t uint16_t int8_t int16_t` (also `char` = `uint8_t`), `float_16t`, `float_24t` (see *Floating point*), pointers, arrays
  (multi-dimensional too), `struct` (nested), `enum`, `typedef`, `const`, `static`, `sizeof`.
* Statements: `if else while do for switch case default break continue goto return`, blocks with
  local declarations anywhere, initializers `= {..}` / `= "text"` (also for locals).
* Expressions: all C operators (`?:`, `,`, compound assignment, `++ --`, casts, `&x`, `*p`, `p->f`,
  `a[i]`, pointer arithmetic and pointer difference).
* Preprocessor: `#include #define` (also function-like, `#`, `##`, `__VA_ARGS__`) `#undef #if #ifdef
  #ifndef #elif #else #endif #pragma once #error #warning`.
* Function pointers: `uint8_t (*op)(uint8_t, uint8_t) = add;`, `typedef void (*task_t)(void);`, arrays and
  struct members of them, `op(1, 2)` / `(*op)(1, 2)`, `&add`, `== 0`, globals initialised with function
  names. A call loads the target into `IY` and does `CALL @ZZ_ICALL` (`JP (IY)`), so the normal
  argument registers stay free: up to **3 parameters**, same as a direct call. Functions bound to
  their own registers with `in(...)`/`out(...)` cannot be pointed to.
* `interrupt void f() { ... }` saves every register pair the body can touch (it looks at the generated
  code: a leaf handler pushes just `AF`/`HL`, a bound routine's `clobber(...)` list is honoured, raw
  asm or an unbound call means all) and restores them before `RET`. It is meant for your `RST38`
  dispatcher and event loop, which call handlers with `JP (HL)`/`RET` and only save `AF BC HL`.
  `void f() asm("@RTC_ALARM_EXEC") { ... }` gives a definition a label of your choosing (the entry
  of your vector table); such a function is always emitted.
* `__at(0x7000)` pins a global to an address (memory mapped I/O): `uint8_t port __at(0x7000);`
* Raw asm anywhere: `asm { LD A, ({x}) ; ADD A, ({gv}) ; LD ({x}), A }`. `{name}` expands to the
  operand text of a variable: `IX+3` for a local (so write `({x})`), `_name` for a global; a function
  name gives its label. `naked` functions have no prologue/epilogue.
* Hand written routines are bound with `extern`:

  ```c
  extern uint16_t triple(uint8_t v) asm("@TRIPLE", in(A), out(HL), clobber(AF, DE));
  extern uint8_t  inb(uint8_t port) asm("$in");     // intrinsics: $in $out $ldir, "RST 0x10" emits that instruction
  ```
  `in(...)` lists the registers the arguments travel in, `out(R)` the result register,
  `clobber(...)` what the routine destroys (everything else survives the call).

### Code generation in one page

* 8 bit values live in `A`, 16 bit values in `HL`; the second operand goes to `E` / `DE`.
* Locals and parameters sit at positive offsets from `IX` (`PUSH IX; LD IX,-N; ADD IX,SP; LD SP,IX`
  ... `POP IX; RET`). `IX` is callee-saved, everything else is clobbered.
* Calls: first arguments in `A`/`HL`, then `E`/`DE`, then `C`/`BC` (8/16 bit), result in `A` / `HL`.
* Arithmetic is tuned for speed (T-states measured with `tests/bench.py`, every routine is checked
  exhaustively / on random inputs against a C reference). Ideas from z80-heaven's math pages
  (unrolled shift-and-add with the multiplier shifted out of `HL`, shifted-subtract for `% 10`):
  * `x * constant`: signed-digit (NAF) Horner scheme, e.g. `x * 1000 = (x << 10) - (x << 5) + (x << 3)`
    spelled with `ADD HL,HL` / `ADD HL,DE` / `SBC HL,DE`; shifts by 8 or more move bytes
    (`LD H,L / LD L,0`). Used while it is cheaper than the call.
  * `u8 * u8` (kept 8 bit) `@ZZ_MUL8` ~203 T (was 345); `u8 * u8 -> u16` `@ZZ_MUL8W` ~235 T (your
    `@MUL16x8`: 431); `u16 * u16` `@ZZ_MUL16` ~290 T when one factor is below 256, ~550 T otherwise (was 500 / 1035).
  * `/` and `%` by a power of two: shifts / `AND`. By another 8 bit constant: shifted-subtract inline
    (no call) while it needs at most 5 (`/`) or 7 (`%`) steps, else `@ZZ_DIV8` ~240 T (your `@DIV8`: 367).
  * `u16 / u8` and `u16 % u8` (constant or `uint8_t` variable): `@ZZ_DIV16x8`, exact for every divisor
    1..255, ~310 T for dividends below 256, ~590 T otherwise (your `@DIV16x8`: 770).
  * `u16 / u16`: `@ZZ_DIVU16` ~357 T for small operands, ~625 T uniform (was 1600); signed `@ZZ_DIVS16` ~540 / 800 T (was 1800).
  `--hand-math` switches back to your `@MUL16x8` / `@DIV8` / `@DIV16x8` where they are exact (`@DIV16x8` needs the Math.z80 of 2026-12 or later, which fixed divisors >= 128).
* `JR` is used when the target is within reach, `JP` otherwise (the assembler silently truncates a
  too-long `JR`, so the compiler computes exact instruction sizes itself).
* 16 bit loads through a pointer use your `RST 0x20`.

## Embedding zazy in a program (the emulator)

zazy is also a library, and the command line compiler keeps building on its own. Nothing of the compiler leaks into the host:

* the host includes one header (`api/zazy/zazy.h`) that only needs the standard library;
* every `#include` inside zazy is **relative** to the including file, so zazy needs no `-I` at all and clang / clangd (`bear -- make`) resolves
  every file the same way, whatever else is on the include path. The emulator has files with the same names (`src/Defs.h`,
  `include/Typelist.h`, `Utils/Utils.h`) and `-I./` would pick yours;
* every symbol of the library lives in `namespace zazy` / `Zazy` (the helpers of `Utils` too). `tests/symbols.sh` checks that, because two different
  definitions of one name (say `Utils::IsAlpha`) in two files of one program are silently merged by the linker.

```
lib/zazy/                  <- a git submodule or a copy of this folder
  api/zazy/zazy.h          <- the API: compileFile / compileText -> { ok, asmText, messages{file,line,col,error,text} }
  api/zazy/Driver.h        <- glue: buildToAsm("x.zz", project) writes x.z80 next to it with INCLUDE paths relative to it
  src/Api.cpp, src/Lexer/Lexer.cpp    <- the two files to compile into the host (or: make libzazy.a)
  lib/zazy.zh, lib/MATH.z80           <- read at run time (Options::libDir)
```

* Your Makefile compiles everything in one `g++` call: add `lib/zazy/src/Api.cpp lib/zazy/src/Lexer/Lexer.cpp` to the sources and
  **`-I./lib/zazy/api` only**. Never `-I./lib/zazy`. `examples/embed/Makefile` is that change applied to the emulator's Makefile, plus a
  `make zazy` target that builds the command line compiler alone (`build/zazy`).
* Static library instead: `make -C lib/zazy libzazy.a`, link it with `-pthread`.
* CMake: `add_subdirectory(lib/zazy)` and `target_link_libraries(emulator PRIVATE zazy::zazy)`. As a subproject only the library is built;
  as the top level project (`cmake -S . -B build`) you also get the `zazy` executable, and `cmake --install` puts `lib/` where the executable finds it
  (`bin/zazy` looks in `../share/zazy/lib`).
* Calls are serialised by a mutex, so compiling from a task thread is fine. Errors are returned as data, nothing is printed by the library.
* `examples/embed/App_Compile.cpp` is the whole change of the emulator's `App::Compile`; `tests/embed.cpp` is a host program that checks all of it
  (it even defines its own `Utils`, `Token` and `Lexer` on purpose).
* The browser build (`em++`): zazy reads `zazy.zh` at run time, so the Makefile preloads `lib/zazy/lib/` into the virtual file system (not tried here, I have no emscripten).

## Keyboard input (stdin)

`lib/KEYBOARD.z80` (your assets) keeps typed chars in a 256 byte ring buffer (`STDIN_BUF`); the keyboard interrupt only
appends (`_ACK_STDIN`), a *listener* task reads. No `_FS_EXEC` is involved:

```c
uint8_t line[16]; uint8_t n;
void on_key() {                          // a task: the event loop runs it when chars arrived, it must drain stdin and return
  uint8_t c;
  while ((c = stdin_get())) {            // 0 = nothing typed (a NUL is never typed)
    if (c == '\n') { /* run the line */ n = 0; }
    else if (n < 16) line[n++] = c;
  }
}
void setup() { task_t old = stdin_listen(on_key); }      // stdin_listen(0) detaches, the old listener is returned
```

`stdin_get() stdin_peek() stdin_count() stdin_flush() stdin_listen(task)`. Without a listener the chars wait (type-ahead is delivered when
one is installed); `INIT` installs `@STDIN_ECHO` (prints on the LCD) by default. See the comments in `KEYBOARD.z80`.

## Floating point

Two types, both done in software by `lib/MATH.z80` (pure Z80 asm in your dialect):

| type | size | format | range | precision |
|---|---|---|---|---|
| `float_24t` | 3 bytes | `s eeeeeee` + 16 bit fraction, bias 63, hidden 1 (the layout of Zeda's z80float) | 2^-62 .. 2^64 | 17 bits, ~5 digits, exactly rounded `+ - * /` and `sqrt` |
| `float_16t` | 2 bytes | IEEE 754 binary16 | 6.1e-5 .. 65504 | 11 bits, ~3 digits (every operation runs in `float_24t` and is rounded when stored) |

* Literals: `1.5`, `.5`, `2e3`, `1.0e-2` are `float_24t`; suffix `h` = `float_16t` (`0.5h`), `f` = `float_24t` explicitly.
  A literal of no explicit type takes the type of the other operand (`h * 2.0` is `float_16t`).
* Operators: `+ - * /`, `< <= > >= == !=`, unary `- + !`, `?:`, conditions (`if (x)`: true when not zero),
  `+= -= *= /=`, casts, arrays / structs / pointers / parameters / return values. Mixed `float_16t` and `float_24t` gives
  `float_24t`; an integer operand is converted to the float type. Not allowed: `% & | ^ ~ << >> ++ --`,
  `switch` on a float, converting between pointers and floats.
* Float to integer truncates toward zero and saturates (a warning is printed for the implicit conversion; cast to silence it).
  Constant expressions are folded in `double` and rounded once.
* Calling convention: first `float_24t` parameter `A:HL`, second `C:DE` (a second float parameter leaves no third parameter);
  `float_16t` travels in `HL` / `DE`. Results come back in `A:HL` / `HL`.
* `NaN` compares **below everything, itself included** (`F24_CMP` gives Z only for two equal numbers), so `x == x` is false for NaN and
  `x < y` is true when `x` is NaN; `inf` behaves as the biggest number. Results below 2^-62 (and `float_16t` subnormals) flush to 0.
* Library: `sqrt fabs floor ceil round trunc` `sin cos tan atan atan2 exp exp2 log log2 log10 pow hypot fmod fmin fmax ldexp`
  (C names for `float_24t`; `f24_*` / `f16_*` are the explicit ones, see `lib/zazy.zh`). The transcendental `float_24t`
  functions are good to ~1e-5 relative, `fmod` is exact. `sin cos tan` reduce exactly up to |x| ~ 400.
  Costs (T-states, average): add ~700, mul ~1200, div ~1600, sqrt ~1300, sin 20k, atan 30k, exp 25k, ln 20k, pow 47k.
* **Only what the program calls is assembled.** The compiler appends `DEFINE F24_MUL ...` for every routine it used and
  `INCLUDE "lib/MATH.z80"` (the file is a set of `IFDEF NAME ... ENDIF` blocks, each one pulling in what it needs).
  This needs your new `Reader` / `Preprocessor` with `DEFINE`, `IFDEF`, `IFNDEF`, `ENDIF`. In your own asm write
  `DEFINE F24_SIN` + `INCLUDE`, or `DEFINE MATH_ALL` for everything (~4.2 kB); groups `MATH_F24`, `MATH_F16`, `MATH_INT`.
  `tools/mathdeps.py` regenerates the dependency cascade at the top of `lib/MATH.z80` after you add a routine.
  `--float-lib PATH` tells the compiler where `MATH.z80` is (default `lib/MATH.z80`).
* Credits: the number format, the packed sign/exponent byte and the `(1+a)(1+b)` multiply come from
  [z80float](https://github.com/Zeda/z80float) by Zeda Thomas (Apache-2.0); the half float handling and the idea of doing
  16 bit operations through a wider format from [Floating-point-Library-for-Z80](https://github.com/DW0RKiN/Floating-point-Library-for-Z80)
  by DW0RKiN (MIT); the integer routines and the series ideas follow
  [z80-heaven math / advanced-math](https://z80-heaven.wikidot.com/advanced-math). The code itself is written for this project.

## Where it differs from ISO C (on purpose)

1. **Width rule.** An operation is done in the *wider operand type*, not in `int`. Constants adopt
   the other operand's type when they fit. `uint8_t + uint8_t` is an 8 bit add (cheap on a Z80);
   it is widened only when the result goes to a wider type, so `uint16_t c = a + b;` keeps the
   carry, while `(a + b) > 300` with two bytes does not. Same width, mixed signedness: 8 bit ->
   `int16_t`, 16 bit -> `uint16_t`. Comparisons, `/`, `%` and `>>` are never widened after the fact.
2. **Comparisons and `!`, `&&`, `||` yield `uint8_t`** (0 or 1), not `int`; so `(a < b) << 8` is 0.
   Cast first when you need more: `(uint16_t)(a < b) << 8`.
3. No `double`/`long` (floats are `float_16t` / `float_24t`), no `varargs`, no bit-fields, no `union`, no function returning a function pointer.
4. Functions take **at most 3 register parameters** and cannot take or return a struct by value
   (pass a pointer). Struct assignment and `struct T a = b;` are fine (`LDIR`).
5. Compound assignment whose target has side effects (`a[i++] += 2`) is rejected with an error.
6. `interrupt` returns with `RET` (what your dispatcher expects), not `RETI`/`RETN`; for a raw hardware
   vector write the `EI`/`RETI` yourself in a `naked` function.

## Tests

```
ZAZY_ASM=/path/to/your/assembler make test      # default: the harness used while writing this
```

* `tests/cases/*.zz` - 22 feature programs (functions, pointers, arrays, strings, structs, macros,
  control flow, compound ops, width rules, asm, long jumps, function pointers, interrupt handlers, float_24t / float_16t, math functions...). Expected output sits in `//> ` lines.
* `tests/mulconst.py`, `tests/divconst.py` - `x * K`, `x / K`, `x % K` for hundreds of constants (`--all`: ~9500 multipliers) and variable operands, compared with Python.
* `tests/floatlib.py` - every `lib/MATH.z80` routine on thousands of vectors against an exact Python model (`+ - * / sqrt`, conversions, compare, f16),
  against `math` with a tolerance for sin / cos / exp / ln / pow ..., stack / IX preservation, T-states; `--split` assembles each routine alone;
  `tests/floaterr.py` - the compile errors and warnings of the float rules; `tests/jrlint.py` - a `JR`/`DJNZ` out of range.
* `tests/initmode.py ASSETS` - programs built with `--init` on top of your real `INIT.z80` (incl. a zazy stdin listener) and `tests/stdin.py ASSETS`, `tests/scancode.py ASSETS` (every scan code under 24 Shift/Ctrl/Caps states), `tests/keys.py ASSETS` (typing sequences through the real keyboard interrupt, `z80run --in-seq`) -
  the stdin ring buffer / listener of your `KEYBOARD.z80` (wrap-around, full buffer, full event queue, type-ahead, the keyboard interrupt handler).
* `tests/bench.py` - cycle table of every math routine (`tools/z80bench`: T-states, min / avg / max, results checked against C).
* `tests/fuzz.py` - random expression programs (16 bit, and `--w8` for 8 bit) compared with a Python
  model of the width rules. Several thousand expressions pass.
* `tests/initmode.py ASSETS_DIR` - checks your own `lib/*.z80` / `src/lib/*.z80` (run it after every library update):
  several program shapes compiled with `--init`, assembled on top of your real `INIT.z80`, the symbols INIT needs (`SETUP`, `MAIN`, `@RTC_ALARM_EXEC`,
  `_RTC_INIT`), duplicate labels, library code that landed in the vector area, every `JR`/`DJNZ` of the libraries in range, and a
  float / integer program that is executed on top of `INIT.z80` with its results read back from RAM.
* They run on `tools/z80run`, a ~300 line documented-flags-only Z80 core. It is a test aid, not a
  replacement for your emulator.

## Things found in your assembler and libraries

These were found while testing; the compiler works around all of them.

* **JR offsets are silently truncated** when the target is out of range (no error). zazy emits `JP` where needed.
* The reader treats the substrings `INCLUDE` / `MACRO` / `ENDM` as directives *even inside labels and
  strings*: zazy renames such labels and splits such strings.
* Duplicate labels silently override each other.
* `LD SP,(nn)` and `ADD IX,HL` are mis-encoded (zazy never emits them); there is no `SLL`.
* `@DIV16x8` used to return wrong results for divisors >= 128 (fixed in the Math.z80 of 2026-12).
  `@DIV8` is exact for all divisors. `@MUL16x8` is exact only while the product fits 16 bits (it adds
  the carry of a partial sum into its multiplier). The built in `@ZZ_*` routines do not have these limits.
* `INIT.z80` calls `_RTC_INIT`, which a program without `RTC.z80` must define (`examples/hello_lcd/app.z80` has a stub).
  The current `INIT.z80` includes `KEYBOARD.z80` itself (after its vector table), so a program must **not** define
  `_SCAN_CODE_INIT` / `@SCAN_CODE_IM` again: the assembler keeps the last of two equal labels silently, and the keyboard
  interrupt would jump to the stub. `tests/initmode.py` reports such duplicates.
* `INIT.z80` calls `SETUP`, queues `MAIN` and has `@RTC_ALARM_EXEC` in its vector table, so a program must provide all three labels (zazy emits an empty `SETUP:` / `MAIN:` when
  you write no `setup()` / `main()`; `@RTC_ALARM_EXEC` comes from `RTC.z80`, or from your `asm("@RTC_ALARM_EXEC")` handler, or from a stub in `app.z80`).
* `_EVENT_PUSH` now returns carry set when the queue is full (the task is dropped); `event_push()` ignores it.

## Layout

```
src/Lexer src/Preprocessor src/Parser src/Sema src/CodeGen   the compiler (header only, plus Lexer.cpp)
src/Compiler.h src/Main.cpp src/Repl.h                      driver (command line)
src/Api.cpp api/zazy/zazy.h api/zazy/Driver.h               library API for host programs, CMakeLists.txt, `make libzazy.a`, examples/embed/
lib/zazy.zh                                                 bindings of your asm routines
tools/z80run.cpp                                            test Z80 core (counts T-states)
tools/z80bench.cpp                                          cycle counter / checker of the runtime routines
tests/ examples/
editors/vscode/                                               VS Code extension (highlighting, completion, hover, diagnostics, file icon), `make vscode` builds the .vsix
```
