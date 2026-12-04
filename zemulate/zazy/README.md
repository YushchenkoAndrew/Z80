# zazy

A small C compiler for your Z80 computer. It reads a C-like language and writes a `.z80` file in
the dialect of your own assembler (`@LABEL:`, `JR cc, label-$`, `INCLUDE`, ...), plugged into
your `INIT.z80`. The output is meant to read like something you wrote by hand: same register
conventions, `RST 0x10` for characters, your routines for the console and LCD, and every
function keeps its `func name(...) -> type;` header comment.

```
 foo.zz --> Preprocessor --> Lexer/Parser --> Semantic (types, folding) --> Codegen --> foo.z80
           #include #define      AST            width rules, lowering      peephole + JR/JP relaxation
```

## Build and use

```
make                       # builds ./zazy and tools/z80run (a tiny headless Z80 used by the tests)
./zazy -o hello.z80 hello.zz                       # normal mode: INCLUDEs your INIT.z80
./zazy --bare -o t.z80 t.zz                        # test mode: own reset code, RST 0x10 -> OUT (0x00),A
```

`make build` compiles your program from the folder that holds `zazy/` and `assets/`: it runs `zazy -O3 --init ../lib/INIT.z80 --lib zazy/lib assets/zazy/main.zz`
(the result is `assets/zazy/main.z80`). Override any part: `make build OPT=-O1 MAIN=assets/zazy/other.zz INIT=... ROOT=.. ZFLAGS="-D DEBUG=1"`.

| option | meaning |
|---|---|
| `--init PATH` | `INCLUDE` path of your `INIT.z80` (default `lib/INIT.z80`, relative to where the *assembler* runs) |
| `--math PATH` | `INCLUDE` path of `Math.z80` (default `src/lib/Math.z80`), added automatically when the code calls `@MUL16x8` / `@DIV8` / `@DIV16x8` (only with `--hand-math`) |
| `--lib DIR` | folder of `zazy.zh`. It also says where the other libraries are: the output `INCLUDE`s `DIR/MATH.z80` (and `DIR/INIT.z80`, `DIR/Math.z80` when they exist) unless `--init` / `--float-lib` / `--math` name them. A relative `DIR` is written relative to the output file (the assembler resolves an `INCLUDE` from the folder of the `.z80`): `zazy -O2 --lib zazy/lib assets/zazy/main.zz` gives `INCLUDE "../../zazy/lib/MATH.z80"` |
| `--hand-math` | call your `@MUL16x8` / `@DIV8` / `@DIV16x8` where they are exact, instead of the built in (faster) routines |
| `--data-base ADDR` | RAM address of the globals (default `0x8000`, SRAM) |
| `--no-comments` | plain asm without the explanatory comments |
| `-O0` `-O1` `-O2` `-O3` | optimisation level, see "Optimising" below (default `-O0`: the code exactly as before). `-O1` = smallest code, `-O2` = same optimiser with the fast runtime routines, `-O3` = fastest |
| `--no-stdlib` | do not read `lib/zazy.zh` |
| `-I DIR`, `-D NAME=VAL` | include folder, macro |
| `--tokens`, `--ast`, `--repl` | debugging aids |

`lib/zazy.zh` (read automatically) holds the `extern` bindings to your routines: `putc`, `puts`,
`lcd_init`, `lcd_putc`, `bin_bcd`, `hex_display`, `event_push`, `inb`, `outb`, ... Add your own the same way.

`struct DateTime { year 0..99, month, day, hour, minute, second }` and `rtc_get(&d)` / `rtc_set(&d)` (bound to `@RTC_GET_DATETIME` / `@RTC_SET_DATETIME` of your `RTC.z80`) are in `lib/zazy.zh` too.

### How a program meets `INIT.z80`

* `void setup()` becomes `SETUP`, `void main()` becomes `MAIN` (your event loop re-runs it).
* When there are globals, `SETUP` starts with `CALL @ZZ_INIT`: it zeroes the bss and copies the
  initial values (kept in ROM) to SRAM with `LDIR`. If you write no `setup()`, a stub is emitted.
* `INIT.z80` includes ASCII, DEFS, LCD, TIMER and EVENT_LOOP itself (all include-guarded), but it needs a few hooks and the
  libraries the *program* calls (`@HEX`/`@REVERSE` live in HEX.z80, `@PRINT` in Utils, `@STR_PRINT` in String, `@BIN_BCD`/`@BCD_BIN` in Adapter); put them once in an asm file and
  `#include "app.z80"` it (see `examples/hello_lcd/app.z80`). `#include "x.z80"` is passed through
  to the output as `INCLUDE "x.z80"`, `#include "x.zh"` is a normal zazy header.
  `#pragma define NAME` is passed through as `DEFINE NAME` in the same place and in source order with those includes, so it can switch on an
  `IFDEF NAME` block of the library included right after it (`#pragma define STRCMP` + `#include "../lib/UTILS.z80"`). It is not the C macro
  `#define` (that one never reaches the asm), and a top level `asm { DEFINE X }` does not work for this: asm blocks are emitted below the includes.
  `#pragma asm LINE` is the general form: one verbatim asm line in the same place and order (`#pragma asm ALLOWED_INTERRUPTS EQU IM_KEYBOARD`).
  Like `asm {}` it lands after the `INCLUDE` of `INIT.z80`.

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
* `used void f() { ... }` marks a function that must survive dead function removal (`-O1`/`-O2`/`-O3`), e.g. one that only your own asm calls by label.
* `interrupt void f() { ... }` saves every register pair the body can touch (it looks at the generated
  code: a leaf handler pushes just `AF`/`HL`, a bound routine's `clobber(...)` list is honoured, raw
  asm or an unbound call means all) and restores them before `RET`. It is meant for your `RST38`
  dispatcher and event loop, which call handlers with `JP (HL)`/`RET` and only save `AF BC HL`.
  `void f() asm("@RTC_ALARM_EXEC") { ... }` gives a definition a label of your choosing (the entry
  of your vector table); such a function is always emitted.
* `__at(0x7000)` pins a global to an address (memory mapped I/O): `uint8_t port __at(0x7000);`
* Raw asm anywhere, one instruction per line (`;` starts a comment up to the end of the line, so `asm { LD A, 1 ; RET }` on one line does not close):
  ```
  asm {
    LD A, ({x})
    ADD A, ({gv})
    LD ({x}), A
  }
  ```
  `{name}` expands to the operand text of a variable: `IX+3` for a local (so write `({x})`), `_name` for a global; a function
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

### Optimising (`-O0` / `-O1` / `-O2` / `-O3`)

`-O0` (default) emits the code exactly as described above, except that `static` functions nothing emitted can reach are dropped (also through other statics, so a header made of `static` functions costs nothing until you call one).
Every level produces the same observable behaviour: `tests/opt.py` runs all `tests/cases` at all levels and
compares the output, `tests/fuzz.py -O3` does the same for random expressions and `tests/fuzzflow.py` for random
programs with loops, `if`, `switch`, `break` / `continue`, calls, arrays and pointers (compiled at all four levels, output must be identical).

| level | what it does |
|---|---|
| `-O1` | **dead function removal**: only functions reachable from `main` / `setup` are emitted (a header full of helpers costs nothing unless used). Always kept: `main`, `setup`, `interrupt` functions, functions with an `asm("@LABEL")` binding, functions whose name appears in a global initialiser or in asm outside any function, and anything marked `used`. |
| | **no stack for the first operand**: in `a op b` where both sides are expressions, the first value waits in `B` (8 bit) or `DE` (16 bit) instead of `PUSH`/`POP` when the code of the second side provably leaves that register alone. |
| | **liveness based clean-up** (`src/Codegen/Opt.h`, ideas of MDLZ80Optimizer, see below): a backward data flow over the branch graph tells which registers and flags are still needed after every instruction. With it: dead loads and ALU ops are deleted; a register or frame slot that already holds the value is not loaded again (`LD A,(IX+3)` twice, `LD (IX+0),L / LD L,(IX+0)`, the value just stored, a constant held in another register); `LD A,(IX+d) / LD L,A` becomes `LD L,(IX+d)`; `LD A,n / LD (IX+d),A` becomes `LD (IX+d),n`; `LD A,0` -> `XOR A`; `CP 0` -> `OR A`; `SUB 1` / `ADD A,1` / `CP 1` -> `DEC A` / `INC A` when the carry (and `A`) are dead; `OR A` after `AND` / `OR` / `XOR` or with dead flags is deleted; `LD A,(IX+d) / INC A / LD (IX+d),A` -> `INC (IX+d)`. Calls to your own functions and bound routines only read the registers of their parameters, so argument set-up is cleaned up too. |
| | **branches**: jump threading (a jump to a `JP` goes straight to its target), `JP` to a `RET` becomes `RET` / `RET cc`, `Jcc X / JP Y / X:` becomes `Jncc Y`. |
| | **frame elimination and registers for locals**: a function whose `(IX+d)` slots are never address-taken loses stores nobody reads; each remaining slot that is not live across a call (and does not collide with another value) moves into `B` / `C` / `D` / `E` (hot loop slots first): `LD A,(IX+d)` is 19 T-states and 3 bytes, `LD A,B` 4 and 1. When no slot is left the whole `PUSH IX / LD IX,-n / ADD IX,SP / LD SP,IX` ... `POP IX` frame disappears. Also `LD L,n / LD H,m` (and `D`/`E`, `B`/`C`) -> one `LD HL,nm`. |
| | **compact runtime**: the multiply / divide routines (`ZZ_MUL8`, `ZZ_MUL8W`, `ZZ_MUL16`, `ZZ_DIV8`, `ZZ_DIV16x8`, `ZZ_DIVU16`, `ZZ_DIVS16`) are linked as loop versions, 14-45 bytes each instead of 100-320 for the unrolled ones, same register contracts. They are 3-6 times slower. `-O1` is the **small** level. |
| `-O2` | the `-O1` optimiser with the **unrolled (fast, large) runtime routines**: everything above except the compact loops. Faster than `-O0` on the test programs and still smaller. |
| `-O3` | the **fastest** level, memory is not a concern: `-O2` plus **loop inversion**: `L: test / Jcc exit / body / JP L` becomes `JP L / body / L: test / Jncc body`, one jump less per iteration (12 T-states); **shift runs**: `SRL A` x n / `ADD A,A` x n become `RRCA` / `RLCA` x min(n, 8-n) + `AND mask` when every flag is dead; **tail calls**: `CALL x` directly before `RET` becomes `JP x` (frameless functions). |

#### `#pragma optimize`: another level for part of the program

```c
#pragma optimize O1          // the NEXT function (or statement) only, then back to the level in effect
void boot_screen() { ... }   // runs once: -O1

void main() {
  #pragma optimize O3        // in front of a statement inside a body: that statement only
  while (n--) { ... }        // -O3 loop

  #pragma optimize O0
  uint8_t a = 1, b = a + 2;  // a declaration counts as a statement
}

#pragma optimize O3 on       // everything up to the matching `off`
uint8_t crc8(...) { ... }
uint8_t checksum(...) { ... }
#pragma optimize O3 off      // back to the level before the `on`
```

`#pragma optimize default` cancels a single pragma that has not been used yet (`default on` / `default off` work as well). A function declaration without a body does not
use a single pragma up, the next definition does. A single pragma inside an `on` region wins for its function / statement, the region level is back after it.
The pragma must be in front of a function or a statement. A bad level, an `off` without an `on`, or an `off` whose level is not the one of the open `on`, is a compile
error. (The older spelling `optimize 1`, `optimize push 3`, `optimize pop` is still accepted.)

**What a level means for a function** (the one where it is *defined*): the code generator, the liveness clean-up, the register locals, loop inversion,
tail calls, and which mul / div routine it calls (`-O1` the compact ones, the others the unrolled ones; when the program links an unrolled routine anyway the
`-O1` code uses it too: no bytes saved by a second copy, and it is faster). `#pragma optimize O0` keeps a function as written (and, like at `-O0`, a non-`static`
one is never removed as unused).

**What it means for a statement** inside a function: the code generated for that statement (and everything nested in it) follows the level: which mul / div routine
it calls, whether its first operand waits in `B` / `DE` instead of the stack, and, for `-O3`, loop inversion, shift runs and tail calls of exactly that code.
The register clean-up (liveness, frame slots) works on the whole function at once at the highest level found in it, so `#pragma optimize O1` on a statement in an `-O0`
function also cleans up the rest of that function; a `0` on a statement cannot switch the clean-up off for it (put the whole function at `0` for that).

What to expect: `-O1`, `-O2` and `-O3` differ in size only by the runtime routines (`-O1`: 14-45 bytes each, the others 100-320 each), so a region at
a higher level costs nothing unless it multiplies or divides by variables. The speed gap between `-O1` and `-O3` is the compact runtime (3-6 times slower
mul / div) plus about 5 % from loop inversion and shift runs. `tests/regions.py` measures `tests/regions/demo.zz` (hot loops plus cold printing):

| variant | bytes | vs `-O0` | T-states | vs `-O0` |
|---|---|---|---|---|
| `-O0` | 1263 | | 13038048 | |
| `-O1` | 858 | -32.1 % | 7556418 | -42.0 % |
| `-O2` | 1049 | -16.9 % | 7546112 | -42.1 % |
| `-O3` | 1049 | -16.9 % | 7180137 | -44.9 % |
| `-O1` + hot functions at `-O3` (`-D MIXED`) | 858 | -32.1 % | 7190639 | -44.8 % |

If the hot code itself multiplies or divides by variables it needs the unrolled routines, and then the mixed build is as big as `-O3` (the compact
routines are only worth it for code that rarely divides).

A function that contains raw `asm` is never touched by the liveness passes (the compiler cannot see what the asm does).
`python3 tests/opt.py --table` prints size and T-states of every test program at the four levels.
Not done (would need a register allocator): keeping loop counters / hot locals in `B`/`C`, inlining, unrolling.

**Credits.** The liveness constraints ("register / flag not used after") and many of the rewrites are the ones
from [MDLZ80Optimizer](https://github.com/santiontanon/mdlz80optimizer) by Santiago Ontanón (Apache License 2.0), whose
`pbo-patterns.txt` was the checklist for what a Z80 peephole optimiser should know. zazy re-implements the relevant rules
natively on its own instruction list, it does not use MDL's code or pattern files.

## Embedding zazy in a program (the emulator)

zazy is also a library, and the command line compiler keeps building on its own. Nothing of the compiler leaks into the host:

* the host includes one header (`api/zazy/zazy.h`) that only needs the standard library;
* every `#include` inside zazy is **relative** to the including file, so zazy needs no `-I` at all and clang / clangd (`bear -- make`) resolves
  every file the same way, whatever else is on the include path. The emulator has files with the same names (`src/Defs.h`,
  `include/Typelist.h`, `Utils/Utils.h`) and `-I./` would pick yours;
* every symbol of the library lives in `namespace zazy` / `Zazy` (the helpers of `Utils` too). `tests/symbols.sh` checks that, because two different
  definitions of one name (say `Utils::IsAlpha`) in two files of one program are silently merged by the linker.

```
zazy/                  <- a git submodule or a copy of this folder
  api/zazy/zazy.h          <- the API: compileFile / compileText -> { ok, asmText, messages{file,line,col,error,text} }
  api/zazy/Driver.h        <- glue: buildToAsm("x.zz", project) writes x.z80 next to it with INCLUDE paths relative to it
  src/Api.cpp                         <- the one file to compile into the host (everything else is header only; or: make libzazy.a)
  lib/zazy.zh, lib/MATH.z80           <- read at run time (Options::libDir)
```

* Your Makefile compiles everything in one `g++` call: add `zazy/src/Api.cpp` to the sources and
  **`-I./zazy/api` only**. Never `-I./zazy`. `examples/embed/Makefile` is that change applied to the emulator's Makefile, plus a
  `make zazy` target that builds the command line compiler alone (`build/zazy`).
* Static library instead: `make -C zazy libzazy.a`, link it with `-pthread`.
* CMake: `add_subdirectory(zazy)` and `target_link_libraries(emulator PRIVATE zazy::zazy)`. As a subproject only the library is built;
  as the top level project (`cmake -S . -B build`) you also get the `zazy` executable, and `cmake --install` puts `lib/` where the executable finds it
  (`bin/zazy` looks in `../share/zazy/lib`).
* Calls are serialised by a mutex, so compiling from a task thread is fine. Errors are returned as data, nothing is printed by the library.
* `examples/embed/App_Compile.cpp` is the whole change of the emulator's `App::Compile`; `tests/embed.cpp` is a host program that checks all of it
  (it even defines its own `Utils`, `Token` and `Lexer` on purpose).
* The browser build (`em++`): zazy reads `zazy.zh` at run time, so the Makefile preloads `zazy/lib/` into the virtual file system (not tried here, I have no emscripten).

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
7. **`if (type name = expr)`** (as in C++) is accepted: the variable lives in the `if` and its `else`, e.g.
   `if (const uint16_t hit = dir_find(d, name)) return hit;`. A `const` scalar local may have a run time
   initializer (const arrays and structs still live in ROM and need constants).

## Tests

```
ZAZY_ASM=/path/to/your/assembler make test      # default: the harness used while writing this
```

* `tests/cases/*.zz` - 26 feature programs (functions, pointers, arrays, strings, structs, macros,
  control flow, compound ops, width rules, asm, long jumps, function pointers, interrupt handlers, float_24t / float_16t, math functions...). Expected output sits in `//> ` lines.
* `tests/mulconst.py`, `tests/divconst.py` - `x * K`, `x / K`, `x % K` for hundreds of constants (`--all`: ~9500 multipliers) and variable operands, compared with Python.
* `tests/floatlib.py` - every `lib/MATH.z80` routine on thousands of vectors against an exact Python model (`+ - * / sqrt`, conversions, compare, f16),
  against `math` with a tolerance for sin / cos / exp / ln / pow ..., stack / IX preservation, T-states; `--split` assembles each routine alone;
  `tests/floaterr.py` - the compile errors and warnings of the float rules; `tests/jrlint.py` - a `JR`/`DJNZ` out of range.
* `tests/initmode.py ASSETS` - programs built with `--init` on top of your real `INIT.z80` (incl. a zazy stdin listener) and `tests/stdin.py ASSETS`, `tests/scancode.py ASSETS` (every scan code under 24 Shift/Ctrl/Caps states), `tests/keys.py ASSETS` (typing sequences through the real keyboard interrupt, `z80run --in-seq`) -
  the stdin ring buffer / listener of your `KEYBOARD.z80` (wrap-around, full buffer, full event queue, type-ahead, the keyboard interrupt handler).
* `tests/fuzzflow.py` - random programs with loops, `if`, `switch`, calls, arrays and pointers; the output at `-O0` to `-O3` must be identical (no model needed).
* `tests/divmul16.py` - signed / unsigned 16 bit `*` `/` `%` on variables against Python at every level; `tests/divconst.py` / `tests/mulconst.py` honour `ZAZY_OPT="-O1"` (`-O2`, `-O3`).
* `tests/regions.py` - footprint and speed of `tests/regions/demo.zz` as `-O0` ... `-O3` and as a mixed build with `#pragma optimize`; the output must be identical.
* `tests/opt.py [--table]` - every case at `-O0` / `-O1` / `-O2` / `-O3` must print the same, dead function removal and the `used` marker (`tests/opt/*.zz`), a sweep of `if` bodies across the `JR` limit; `tests/run.py -O1|-O2` and `tests/fuzz.py -O1|-O2` run the normal suites optimised.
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
src/Lexer.h Token.h Preprocessor.h Parser/ Semantic.h Symbols.h Codegen/   the compiler (header only)
src/Compiler.h src/Main.cpp src/Repl.h                      driver (command line)
src/Api.cpp api/zazy/zazy.h api/zazy/Driver.h               library API for host programs, CMakeLists.txt, `make libzazy.a`, examples/embed/
lib/zazy.zh                                                 bindings of your asm routines
tools/z80run.cpp                                            test Z80 core (counts T-states)
tools/z80bench.cpp                                          cycle counter / checker of the runtime routines
tests/ examples/
editors/vscode/                                               VS Code extension (highlighting, completion, hover, diagnostics, file icon), `make vscode` builds the .vsix
```
