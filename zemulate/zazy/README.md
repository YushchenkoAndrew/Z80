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
| `--heap` | the globals are allocated with `_MALLOC` at start-up (**the default** in normal mode, see "Globals live in the heap"); with `--bare` it also calls `@MINIT` itself |
| `--data-base ADDR` | old behaviour: the globals are assembled at a fixed RAM address (e.g. `0x8000`), nothing is allocated. Cannot be combined with `--heap` |
| `--map FILE` | write a memory report (`-` prints it), see "Memory report" below |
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
* When there are globals, `SETUP` starts with `CALL @ZZ_INIT`: it reserves the memory of the globals (see below), zeroes the bss and copies the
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

### Globals live in the heap

The compiler no longer writes to a fixed `0x8000` by itself (that is where your heap header lives). `@ZZ_INIT` first asks the allocator for
what the program's globals need, then uses it:

```
LD HL, <data + bss bytes>   ; what the globals need
CALL _MALLOC                ; reserved, nobody else gets this memory
LD DE, ZZ_DATA              ; where the globals were assembled (MEMORY_SRAM_ADDR + MEMORY_BLK_HDR)
OR A / SBC HL, DE           ; _MALLOC must return exactly that address
JR NZ, @ZZ_INIT_fail-$      ; it did not -> HALT
```

The first `_MALLOC` on an empty heap always returns the first block's data address (`0x8004` with a 4 byte header), so the globals can be
addressed absolutely (fast `LD A,(nn)`) and still belong to the heap: every later `_MALLOC` comes after them and `_FREE` never hands them out.
What your `INIT.z80` has to do:

* `#pragma define MINIT`, `MALLOC` and `FREE`, then `#include` the malloc library **before** anything uses the globals (it provides
  `MEMORY_SRAM_ADDR` and `MEMORY_BLK_HDR`, which the generated `ZZ_DATA EQU` uses);
* call `@MINIT` **before** `CALL SETUP` (and remove your own `minit()` from `setup()`, otherwise the globals are wiped);
* if `@ZZ_INIT_fail` is reached (`MINIT` was not called, or the heap is smaller than the globals) the computer halts.

`lib/zazy.zh` (included automatically) binds the heap for your own code: `void* malloc(uint16_t size)` (0 = out of memory), `void free(void* p)` and
`void minit()`. They are plain `extern`s onto `_MALLOC`, `_FREE` and `@MINIT`, so the library must be in your program as above:

```c
uint8_t* buf = (uint8_t*)malloc(100);
if (buf) { memset(buf, 0, 100); /* ... */ free(buf); }
```

`--data-base 0x8000` gives the old layout (no allocation) for programs that do not use the heap.

### Variables in a register (`#pragma reg`)

```c
#pragma reg IY
struct Blk* blk = (struct Blk*)MEMORY_SRAM;     // lives in IY: no RAM, no address

#pragma reg IYL
uint8_t ticks;                                  // 8 bit variables live in the halves IYL / IYH

#pragma reg BC'
uint16_t total;                                 // the shadow bank: BC' DE' HL' (16 bit), B' C' D' E' H' L' (8 bit)
```

`#pragma reg R` is for the **next global variable** (one variable per pragma). `@ZZ_INIT` loads the start value (0 without an
initializer), after that the variable *is* the register: it survives calls, `interrupt` handlers and the optimiser, and every
function sees the same value, like any global.

**Which registers.** Only the ones that nothing else needs, everywhere:

| register | holds | |
|---|---|---|
| `IY` | 16 bit: pointer, `uint16_t`, `int16_t`, `float_16t` | `blk->field`, `*blk`, `blk[3]` become `(IY+d)`, `blk++` is `INC IY`, `blk = 0x8100` is `LD IY,nn` |
| `IYL`, `IYH` | 8 bit (`uint8_t`, `int8_t`, `char`) | `INC IYL`, `ADD A,IYL`, `LD A,IYL` ... (the halves are undocumented Z80 opcodes; your assembler has no mnemonic for them, so zazy writes them as `DB 0xFD, 0x7D ; LD A, IYL`) |
| `BC'` `DE'` `HL'` | 16 bit | shadow bank, see below: every access is wrapped in `EXX` ... `EXX` |
| `B'` `C'` `D'` `E'` `H'` `L'` | 8 bit | the halves of the shadow pairs (a pair and its halves exclude each other, `B'` and `C'` are free of each other) |

`IY` and `IYL` / `IYH` overlap, so either one 16 bit variable or up to two 8 bit ones; the same for each shadow pair. Any other register is refused with the reason:
`HL`, `DE`, `BC`, `A`, `B` ... `L` (the main bank) are the working registers of every expression and every call (accumulator, second operand, argument and
result registers: a variable there would be overwritten by the next `+`, and keeping it would need another calling convention for every function and library routine),
`IX` is the frame pointer (and MATH.z80 / the malloc library borrow it), `A'` can only be reached with `EX AF,AF'`, which swaps the flags too.

**The shadow bank.** Nothing the compiler or the delivered libraries generate uses `EXX`, so `BC'` `DE'` `HL'` are free. A register of the shadow bank cannot be
named by an instruction, so each access swaps the banks for the length of one instruction: `a++` on a variable in `BC'` is `EXX / INC BC / EXX`, `x = a` into `HL` is
`EXX / PUSH BC / EXX / POP HL`, `ADD A, C'` is `EXX / ADD A,C / EXX` (`EXX` changes no flag, `A` is not part of the bank). Two accesses in a row share one `EXX` pair.
It costs 8 T-states per access on top of the instruction (4 per `EXX`) and no RAM; it is for a counter, a pointer or a flag that is touched often and must stay out of
the way of everything else. What you must know:
* **No interrupt handler may touch the variable, and none may call a function that does**: an interrupt that arrives between the two `EXX` would find the banks swapped.
  zazy refuses this at compile time (`... is called from the interrupt handler 'isr'`). A handler that does not use the variable is fine (it saves and restores what it uses).
* **Your own asm must leave the shadow bank alone**: no `EXX` in `asm { }`, in a routine bound with `extern ... asm("@X")` or in an interrupt dispatcher that switches banks for speed
  (a variable in `BC'` would be overwritten). Check `INIT.z80` and your libraries before using it.
* a pair variable takes `PUSH` / `POP` to move between the banks, so a 16 bit shadow variable costs more than an `IY` one; 8 bit ones are cheap (`LD A,C'`).
* the same rules as for `IY`: globals only, no `extern` / `const` / `__at` / array / struct / `float_24t`, `&v` is an error.

**What it costs / saves.** Reading into `HL` is `PUSH IY / POP HL` (25 T-states, a `LD HL,(nn)` is 16), writing is `PUSH HL / POP IY`, so a register
variable is a win where it is used as a *pointer* (`LD A,(IY+2)` 19 T-states against `LD HL,(blk) / LD DE,2 / ADD HL,DE / LD A,(HL)` 40), counted
(`INC IY` 10 against 38) or loaded with a constant (`LD IY,nn` 14 against 26), and for 8 bit values (`LD A,IYL` 8 against `LD A,(nn)` 13).
A pointer field offset has to fit `0..127`, bigger ones go through `PUSH IY / POP HL` and an add.

**Rules**
* globals only; no `extern`, `const`, `__at`, arrays, structs, `float_24t`; `&blk` is an error (a register has no address).
* a call through a function pointer normally carries the target in IY; while a variable lives in IY it travels in IX instead (`PUSH IX / LD IX,target / CALL @ZZ_ICALLX / POP IX`; every callee keeps IX).
* `interrupt` handlers do not save IY (a change of the variable they make is meant to stay); the other registers they use are saved as before.
* a hand written routine that destroys IY must say so, `extern void f() asm("@F", clobber(IY))`: the compiler brackets the call with `PUSH IY / POP IY`. Without a `clobber` list a routine is assumed to leave IY alone, like IX (the libraries delivered with zazy do).
* your own `asm { }` and asm files must leave IY alone as well (`{blk}` inside `asm { }` gives `IY`).
* the optimiser does not keep a copy of the variable in another register: every read is a read of the register, so an interrupt handler's change is seen.

## The language

C, reduced to what is useful here.

* Types: `void uint8_t uint16_t int8_t int16_t` (also `char` = `uint8_t`), `float_16t`, `float_24t` (see *Floating point*), pointers, arrays
  (multi-dimensional too), `struct` (nested), `union`, bit-fields, `enum`, `typedef`, `const`, `volatile`, `static`, `inline`, `sizeof`.
* `const` as in C: `const T* p` keeps what `p` points to read only, `T* const p` keeps the pointer itself read only (no `p = ..`, `p++`, `p += ..`; `*p` and `p->f` stay writable), `const T* const p` both. Parameters, locals, globals, array elements and typedef'd pointers (`const P p`) follow the same rule.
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
* `#pragma used` in front of a function marks it as one that must survive dead function removal (`-O1`/`-O2`/`-O3`), e.g. one that only your own asm calls by label.
  (It replaces the old `used` keyword, which is now an error that says so.)
* `static` on a function or a global (file scope) makes it **private to the file it is written in**: another file (an `#include`d `.zz` or `.zh`, a header included) that names it gets
  `'f' is static in a.zz and can only be used there`, a prototype of it in another file is a different function (`used but never defined`). Two files may each have a static of the same name:
  the labels stay `@f` / `_x` while the name is unique and become `@f_s1` / `@f_s2` (one number per file) when another symbol of the program has it, so asm that names `@f` keeps working.
  A declaration without `static` after a static one of the same file stays private (as in C), a `static` after a non-static one of the same file is an error. An `inline` function that names a
  static of its own file is called, not expanded, from another file. A static function nothing reaches is not emitted (also at `-O0`). `inline` / `static inline`: a function whose body
  is a single `return expr;` (or one expression statement, or nothing, for a `void` one) is **expanded at its calls**: no `CALL`, no argument registers, no frame, and
  the optimiser sees the expression in its context. Every argument is converted to the type of its parameter first, so the result is the one of a call. An argument that
  does something (a call, `++`, a `volatile` read) is evaluated exactly once: when the parameter is used more than once, or only under `&&` `||` `?:`, the call stays a call.
  Anything `inline` cannot expand (more than one statement, recursion, an assigned parameter, `naked`, `interrupt`, an `asm(..)` binding) stays an ordinary function, so `inline`
  is a hint that never changes the result. The function is still emitted when its address is taken. A `static inline` function nothing calls costs nothing.
* `volatile uint8_t port __at(0x7000);` / `volatile uint8_t* p`: **every access really happens**, in the order written, at every `-O` level. A read is never dropped,
  merged with another or answered from a register, a store is never removed, `port;` alone is a read, `port++` is a read and a write, `while (!(port & 1)) {}` reads each
  round. The optimiser keeps its hands off these instructions, everything around them is optimised as usual. `volatile` works on variables, struct members (`struct R { volatile uint8_t b; }`),
  pointees (`volatile uint8_t*`) and through `->` / `[]`. (Hardware registers behind `__at` are the use case; ordinary globals need none.)
* **`union`** (`union U { uint8_t b[2]; uint16_t w; }`): every member starts at offset 0, the size is the largest member. A union or struct without a name inside a struct
  (`struct T { uint8_t tag; union { uint8_t lo; uint16_t full; }; }`) makes its members members of the outer struct: `t.lo`, `t->full`. `struct X` and `union X` share one tag namespace.
* **Bit-fields** (`struct F { uint8_t a : 3; uint8_t b : 5; int8_t s : 4; uint16_t w : 10; uint8_t : 2; uint8_t : 0; }`): packed from the lowest bit into a unit of the
  declared type; a field never straddles two units, so `uint8_t a:5; uint8_t b:5;` use two bytes. `: 0` ends the unit, a field without a name is padding. A read is a shift and a mask
  (sign extended for a signed type), `=` `op=` `++` `--` read-modify-write the unit: `f.b = 12` is `LD A,(f) / AND 7 / OR 0x60 / LD (f),A`. A bit-field has no address (`&f.b` is an error) and
  the lvalue it is reached through is evaluated several times, so it must not contain a call or `++` (`p()->a = 1` is refused, `arr[i].a = 1` is fine). Layout is zazy's own
  (packed structs, little endian units): it is not the layout of any C compiler, so do not use it for data shared with another program.
* **Designated initializers**: `struct P p = { .b = 2, .c = 0x1234 };`, `uint8_t a[8] = { [1] = 5, [6] = 9, 3 };` (an entry after a designator continues from it),
  `struct Q q = { .p[1].c = 77 }`, `union U u = { .w = 0xA1B2 };`, a member of an unnamed union by its name. Members nobody names are zero. `uint8_t a[] = { [7] = 1 }`
  has 8 elements. Locals are filled with stores and one `zz_memset` for a gap, globals are part of the image. (Brace elision is not supported: nested aggregates need their own braces.)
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
  Anything else in braces is a **constant expression** that the compiler calculates and writes as a number: `#define` values, enumerators,
  `sizeof`, casts and the C operators. No C `#define` is ever emitted into the asm, and macros outside the braces are not expanded:
  ```
  #define MEMORY_SRAM 0x8000
  #define MEMORY_SIZE 0x1000
  asm {
    LD ({MEMORY_SRAM}), HL                                       ; LD (0x8000), HL
    LD HL, {MEMORY_SIZE-sizeof(uint16_t)-sizeof(uint16_t)}       ; LD HL, 0x0FFC
  }
  asm("LD A, {MEMORY_SRAM >> 8}");                               ; the string form works the same
  ```
  Only a lone name stays a reference (`{buf}`); `{buf+1}` is an error (the compiler does not do label arithmetic, write `LD HL, {buf}` then `INC HL`).
  `;` comments inside the asm are left untouched.
  For the optimiser (`-O1` and up) a line of plain instructions (`CALL x`, `DI`, `LD (_g), HL` ...: no label, no jump, no `RET`, nothing that names
  IX / IY / SP, so no `{local}`) is a black box that may use and destroy every register: the rest of the function is still optimised around it, and a value that
  has to survive it is saved. A block with a label, a jump or a `{local}` keeps the whole function as written.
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
| `-O1` | **dead function removal**: only functions reachable from `main` / `setup` are emitted (a header full of helpers costs nothing unless used). Always kept: `main`, `setup`, `interrupt` functions, functions with an `asm("@LABEL")` binding, functions whose name appears in a global initialiser or in asm outside any function, and anything marked `#pragma used`. |
| | **no stack for the first operand**: in `a op b` where both sides are expressions, the first value waits in `B` (8 bit) or `DE` (16 bit) instead of `PUSH`/`POP` when the code of the second side provably leaves that register alone. |
| | **liveness based clean-up** (`src/Codegen/Opt.h`, ideas of MDLZ80Optimizer, see below): a backward data flow over the branch graph tells which registers and flags are still needed after every instruction. With it: dead loads and ALU ops are deleted; a register or frame slot that already holds the value is not loaded again (`LD A,(IX+3)` twice, `LD (IX+0),L / LD L,(IX+0)`, the value just stored, a constant held in another register); `LD A,(IX+d) / LD L,A` becomes `LD L,(IX+d)`; `LD A,n / LD (IX+d),A` becomes `LD (IX+d),n`; `LD A,0` -> `XOR A`; `CP 0` -> `OR A`; `SUB 1` / `ADD A,1` / `CP 1` -> `DEC A` / `INC A` when the carry (and `A`) are dead; `OR A` after `AND` / `OR` / `XOR` or with dead flags is deleted; `LD A,(IX+d) / INC A / LD (IX+d),A` -> `INC (IX+d)`. Calls to your own functions and bound routines only read the registers of their parameters, so argument set-up is cleaned up too. |
| | **branches**: jump threading (a jump to a `JP` goes straight to its target), `JP` to a `RET` becomes `RET` / `RET cc`, `Jcc X / JP Y / X:` becomes `Jncc Y`. |
| | **frame elimination and registers for locals**: a function whose `(IX+d)` slots are never address-taken loses stores nobody reads; each remaining slot that is not live across a call (and does not collide with another value) moves into `B` / `C` / `D` / `E` (hot loop slots first): `LD A,(IX+d)` is 19 T-states and 3 bytes, `LD A,B` 4 and 1. When no slot is left the whole `PUSH IX / LD IX,-n / ADD IX,SP / LD SP,IX` ... `POP IX` frame disappears. Also `LD L,n / LD H,m` (and `D`/`E`, `B`/`C`) -> one `LD HL,nm`. |
| | **compact runtime**: the multiply / divide routines (`ZZ_MUL8`, `ZZ_MUL8W`, `ZZ_MUL16`, `ZZ_DIV8`, `ZZ_DIV16x8`, `ZZ_DIVU16`, `ZZ_DIVS16`) are linked as loop versions, 14-45 bytes each instead of 100-320 for the unrolled ones, same register contracts. They are 3-6 times slower. `-O1` is the **small** level. |
| `-O2` | the `-O1` optimiser with the **unrolled (fast, large) runtime routines**: everything above except the compact loops. Faster than `-O0` on the test programs and still smaller. |
| `-O3` | the **fastest** level, memory is not a concern: `-O2` plus **loop inversion**: `L: test / Jcc exit / body / JP L` becomes `JP L / body / L: test / Jncc body`, one jump less per iteration (12 T-states); **shift runs**: `SRL A` x n / `ADD A,A` x n become `RRCA` / `RLCA` x min(n, 8-n) + `AND mask` when every flag is dead; **tail calls**: `CALL x` directly before `RET` becomes `JP x` (frameless functions). |

#### What the levels do to calls, registers, loops and switches

| | `-O1` | `-O2` | `-O3` |
|---|---|---|---|
| **callee clobber sets**: a call to a function whose code is known destroys only the registers that code writes (`Opt::written`, callee first); values kept in B / C / D / E / H / L survive it, `PUSH` / `POP` around calls and spills disappear. Bound / `extern` routines use their `clobber(...)` list, interrupt handlers, naked and raw-asm functions assume everything. | yes | yes | yes |
| **register pairs**: a 16 bit local is kept in BC (low C / high B) or DE (low E / high D) when its slots are used as a pair; hot loop slots first (weights are T-states x 8^loop depth), copies (`LD E,C`) are propagated, `LD HL,label` / label + constant folds, unreachable code and `CALL` + `RET` -> `JP` | yes | yes | yes |
| **block copy / fill idioms**: `for (i = 0; i < n; i++) d[i] = s[i];` -> `LDIR` (forward, so an overlapping copy has the loop's result; `n` may be 0, 8 or 16 bit), `d[i] = v` with a value that does not change -> `zz_memset` | yes | yes | yes |
| **pointer walks**: `a[i]` in a counted loop becomes a pointer in BC / DE that is stepped (`INC DE`, `LD (DE),A`...) instead of `base + i * size` every round; the counter is left alone unless something reads it | | yes | yes |
| **`DJNZ`**: a byte counter that only counts (no read in the body, dead at the exit) becomes `LD B,n ... DJNZ`; count-down `while (n--)` and count-up `i < n` shapes | | yes | yes |
| **16 bit unsigned compare with a constant**: `SUB / SBC` chain on the carry instead of a `CALL` or a 16 bit subtract when only the carry is read (exhaustively checked over all 65536 values and every operator, `tests/cmp16.py`) | yes | yes | yes |
| **loop inversion**: `JP L / body / L: test / Jncc body`; the entry jump is left out when the first test provably passes and nothing in the body reads A or the flags the test leaves | | | yes |
| **`switch`** on a byte or a 16 bit int / enum: *dense* (range <= 128): one indexed jump (`SUB min / CP range / JP NC,default / ADD A,A ... JP (HL)` and a table of `DW`, about 88 T-states whichever case; holes go to `default`); *sparse*: binary search with `CP k / JP Z / JP C`. -O1 uses a table only when it is smaller than the compares (20 + 2 x range bytes against about 5 per case); -O2 needs >= 12 cases (>= 10 for 16 bits), -O3 >= 9 (>= 8); search: -O2 >= 12, -O3 >= 8 cases (bytes only). 16 bit sparse switches stay a chain. | table if smaller | table, search | table, search |
| **small leaves are expanded**: a function that is one `return expr;` of at most 10 nodes without a call is expanded at its calls, constant arguments fold; the function itself stays (address taken, asm, calls from code at a lower level). Arguments with side effects are evaluated once and in order; a constant argument for a parameter narrower than the result is left to the call. | | | yes |
| **16 bit counted loops**: `for (uint16_t i = c0; i < K; i++)` with constant `c0 <= K`, `K` in range, nothing but the step changing `i` (not assigned, `++`'d, address-taken or shadowed in the body) tests `i != K` instead; a 16 bit `x == K` / `x != K` against a constant is `LD A,lo / CP K&255 / JR NZ / LD A,hi / CP K>>8 / JR NZ` (23 T-states while the low bytes differ, the subtract needs 34). Exact unsigned semantics: `i` visits every value from `c0` to `K`. | | yes | yes |
| **a pair that lives in HL** (pointer walks over structs, accumulators): inside a loop of straight code `LD L,E / LD H,D ... LD E,L / LD D,H` and `INC DE` next to `INC HL` cost nothing, HL is the pair and is moved with `INC HL` / `DEC HL` to the next field; two neighbouring bytes combined with `ADD` / `ADC` / `AND` / `OR` / `XOR` are read in place (`INC (HL) / LD A,(HL) / INC HL / ADD A,(HL) / LD (HL),A`, no temporary); a counter in C / D / E whose step is followed by pointer steps moves to B so that `DJNZ` can take it | | yes | yes |
| **global scalars in a loop**: a global (not `volatile`, never `&`-taken, not named in an interrupt handler, in the functions the loop calls or in asm) that a `while` / `do` / `for` without calls, `return`, `goto`, labels or asm reads and writes is kept in a local for the loop and written back at the end (`big += i` in a loop is `ADD HL,BC`, not a load and a store per round). Interrupt handlers and other code only see the value after the loop: use `volatile` for anything they must see change. | | | yes |
| **constant chains**: `ADD A,5 / ADD A,3` -> `ADD A,8`, `SUB` / `INC A` / `DEC A` mixed, `AND` / `OR` / `XOR` pairs with one constant, `INC HL` runs next to `LD DE,k / ADD HL,DE` -> one add or fewer `INC`s; only when the flags the longer form leaves are dead (the logic chains give the same flags either way). `CP n` of a register that is known to hold a constant decides the following `JR cc` at compile time. | yes | yes | yes |
| **copies for constant arguments**: a call whose arguments are constants (`emit(1, x)`) gets a copy of the function (`emit_c1`) with the constant loaded at its start and the optimiser run again over it: the branches on the argument, the compares, shifts and loop bounds that depend on it fold away. A copy is made when the weighted T-states it saves (a call in a loop x8, loops inside the function x8) outweigh its bytes (>= 6 T-states per byte, >= 12 T-states per call, never larger than the original + 2 bytes), at most 4 per function, never for recursive functions, functions with `asm` blocks, interrupt / naked / bound ones. The generic function stays for calls with variable arguments; when every call went to a copy and nothing else names it, it is dropped. Measured: a function with three modes called from a loop, 44241 -> 31241 T-states, 342 -> 346 bytes. | | | yes |

Measured (T-states, `tests/optbench.py`, `-O3` against the code of before these passes): `for (i < 64) buf[i] = v` 4822 -> about 1700, 16 byte copy 2894 -> about 400, a dense 12 case switch in a loop 15037 -> 10730 (the chain 8 N + 16 T-states per call, the table 88), a sparse 20 case switch 20787 -> 12547, a call of a small leaf 712 -> 363.
**Profitability.** Two transformations only pay when the register allocation has room for what they add: a global kept in a local while a loop runs (-O3) and a pointer walk (-O2 and up). A function that has such transformations is built with all of them, with none and (2..4 of them) with one at a time, and the variant with the fewest loop weighted T-states wins (equal: fewer bytes, then the direct access). The estimate is made on the final code of the function, so the copy at the start, the write back after the loop, register moves, stack spills and reloads and a frame that appears are all in it; the weight is 8 per loop level (at most two levels). A promoted 16 bit global that has to be split into `C` and a stack slot, or a walking pointer that lives in the frame, is not done. Output of a program without such candidates is unchanged and built once, the others take 3 or more builds (a few milliseconds each).

Not done: a switch on 16 bits with sparse cases is still a chain, no induction variable strength reduction beyond the pointer walk, the copies are made only for arguments that are constants at the call (not for a value that is constant on only some paths), and a copy's size counts once per call site that needs it.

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

### Why did the compiler generate this? (`--opt-report`, `--time-report`)

```
zazy -O3 prog.zz -o prog.z80 --opt-report report.txt        # FILE - = stderr (stdout carries the asm with -o -)
         --opt-report-fn NAME        only that function (repeatable)
         --opt-report-only CATS      inline promote walk block eqloop switch arith clone passes builds
         --spec all | none | F=MASK  no profitability builds, force the speculative transformations (see below)
         --time-report FILE          where the compile time goes
```

The report is off by default; with it on the asm is the same (tests/report.py compares every test at -O0 ... -O3) and it is deterministic. Per function: size
and T-states before / after the clean-up passes, the stack frame, every decision (inlining, global promotion, pointer walking, LDIR / fill idioms,
equality loops, switch strategy, multiplication by a constant, constant-argument copies) as APPLIED / REJECTED / SKIPPED with its reason and, where there
is one, the estimated T and byte difference, then what every clean-up pass saved (`value tracking`, `rewrite rules`, ..., each measured when it fired), and the
profitability builds. Where the compiler has no reliable cost or reason the report says "not measured at this decision" and does not make one up.
All the numbers are the cost model's, never a measured run time.

**The cost model.** Four numbers are kept apart: static size, the T-states of one execution, the loop weighted T-states (what the optimiser compares: x8 per loop
level, two levels at most, a loop is a label with a later jump back to it, several jumps back are one loop) and the T-states measured on the emulator. `tests/costmodel.py`
checks every one of 186 instruction forms against the assembler's bytes, the emulator's T-states and the Zilog manual; `tests/costweight.py` pins the loop
weights; `tests/costloops.py` compares the estimate with the emulator for forced transformations over loop shapes and trip counts. The known inaccuracies (x8 is not a trip
count, the third nesting level counts as the second, a call's body is not in the loop around it, LDIR counts one iteration, branches are costed before `relax()`)
are listed with their evidence in `tests/costmodel.md`.

**Profitability.** At -O3 a function with speculative transformations (global promotion, pointer walking) is built with all of them, none, each alone (2 to 4 of them) and then,
from the best of those, with one transformation switched at a time while that is cheaper (4 rounds at most, functions with up to 8 of them; larger ones: all / none only).
Every mask is built once, and the program with the winning masks is not built again if one of the builds had it. Functions are taken as independent of each other. `tests/interact.py`
builds every mask of generated multi-loop functions: the old search (all / none / singles) missed the best combination in about half of them, this one ends on the best by estimate in
92 % (exhaustive search: 100 %, 1.7 times the builds) and on the emulator the result is about 9 % faster on those functions. `--spec F=MASK` (bit i = the i-th transformation of F, shown in the report) forces masks.

**Compile time.** `--time-report` prints inclusive times per phase (preprocess, parse, semantic, codegen, every optimiser pass, the cost model, text emission). Most of it is the clean-up
passes (each makes one rewrite and rescans: about quadratic in the size of a function); the cost model and the search bookkeeping are about 1 %. `tests/timing.py` checks the report and the build counts.

## Memory report (`--map FILE`)

`zazy --map prog.map -O2 prog.zz` writes (`--map -` prints) what the program takes, without opening the `.sym`:

```
;; zazy memory report of m.zz
;; level -O2, --bare, globals at 0x8000

== CODE: what the compiler emitted, in the order it is assembled (offsets count from the first function)
   '+' after a size: the function has hand written asm of a size that is not known here

  offset    bytes  frame  stack  function
  0x0000      108      8     12  pu
  0x006C       37      1      5  fib [recursive: the stack grows with the depth]
  0x0091        7      7     11  leaf
  0x0098        9      0      2  isr [interrupt]
  0x00A1       43      0     14  main  (MAIN) [calls recursive code]
  total code: 204 bytes
  stack = worst case in bytes with the callees; library routines and interrupt pushes are not counted

== RUNTIME ROUTINES linked in (built into the compiler)
      142  @ZZ_DIV16x8
       66  @ZZ_DIV8
  total runtime: 208 bytes

== VARIABLES
  where                 size  name
  __at 0x7000                  1  port
  register IY                  2  fast
  rom                          3  tab
  .data +0  (0x8000)           1  counter
  .bss +0  (0x8001)            8  big

  .data 1 bytes (also kept as an image in ROM, copied at start up)   .bss 8 bytes
  read only data 3 bytes,  0 string(s) 0 bytes
  RAM used by globals: 0x8000 .. 0x8008

== TOTALS
  program image (code + runtime + ROM data + .data image + strings): about 416 bytes
  RAM for globals: 9 bytes
  stack: 14 bytes from main (library routines and interrupts come on top)
```

* **CODE**: the bytes of every emitted function (exact: the compiler knows the size of every instruction it writes and checks the offsets against the assembler, `tests/mapcheck.py`;
  a `+` means hand written `asm { }` of a size it cannot see), the offset from the first function, the **frame** (bytes below `IX`) and the worst case **stack**
  (frames + saved `IX` + return addresses along the deepest call chain; recursion is flagged, library routines and interrupts come on top).
* **RUNTIME ROUTINES**: the multiply / divide / compare helpers linked in, with their size. The libraries you `INCLUDE` are listed by name (their sizes are in the assembler's `.sym`).
* **VARIABLES**: where each global lives (`.data` initialised from a ROM image, `.bss` zeroed, `rom` for `const`, `__at` address, register), its size and, with `--data-base`, its address.
  With the heap (the default) the globals are one block taken from it at start up, the report gives the size.
* **TOTALS**: program image (code + runtime + ROM data + `.data` image + strings), RAM for globals, stack from `main`.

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
3. No `double`/`long` (floats are `float_16t` / `float_24t`), no `varargs`, no function returning a function pointer. Bit-fields and unions have zazy's own layout (see "The language").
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

* `tests/cases/*.zz` - 40 feature programs (functions, pointers, arrays, strings, structs, macros,
  control flow, compound ops, width rules, asm, long jumps, function pointers, interrupt handlers, float_24t / float_16t, math functions...). Expected output sits in `//> ` lines.
* `tests/mulconst.py`, `tests/divconst.py` - `x * K`, `x / K`, `x % K` for hundreds of constants (`--all`: ~9500 multipliers) and variable operands, compared with Python.
* `tests/floatlib.py` - every `lib/MATH.z80` routine on thousands of vectors against an exact Python model (`+ - * / sqrt`, conversions, compare, f16),
  against `math` with a tolerance for sin / cos / exp / ln / pow ..., stack / IX preservation, T-states; `--split` assembles each routine alone;
  `tests/floaterr.py` - the compile errors and warnings of the float rules; `tests/jrlint.py` - a `JR`/`DJNZ` out of range.
* `tests/initmode.py ASSETS` - programs built with `--init` on top of your real `INIT.z80` (incl. a zazy stdin listener) and `tests/stdin.py ASSETS`, `tests/scancode.py ASSETS` (every scan code under 24 Shift/Ctrl/Caps states), `tests/keys.py ASSETS` (typing sequences through the real keyboard interrupt, `z80run --in-seq`) -
  the stdin ring buffer / listener of your `KEYBOARD.z80` (wrap-around, full buffer, full event queue, type-ahead, the keyboard interrupt handler).
* `tests/fuzzflow.py` - random programs with loops, `if`, `switch`, calls, arrays and pointers; the output at `-O0` to `-O3` must be identical (no model needed).
* `tests/divmul16.py` - signed / unsigned 16 bit `*` `/` `%` on variables against Python at every level; `tests/divconst.py` / `tests/mulconst.py` honour `ZAZY_OPT="-O1"` (`-O2`, `-O3`).
* `tests/regvar.py` - `#pragma reg`: the refused registers / uses with their messages and the code that comes out; the runs are `tests/cases/29..32_regvar_*.zz` and `38_regvar_shadow.zz`, and `tests/fuzz.py --reg [--shadow]` / `tests/fuzzflow.py --reg` check that variables in IY / IYL / IYH / BC' / B' ... give the results of the same program with variables in RAM.
* `tests/volatile.py` - every access of a `volatile` object is in the code, in order, at `-O0` ... `-O3`, while the same accesses of a plain object are optimised. `tests/features.py` - what `inline`, `static`, `#pragma used`, `union`, designated initializers, bit-fields and `--map` write or refuse. `tests/mapcheck.py` - the offsets of `--map` against the symbols of the assembler, on every program of `tests/cases`. `tests/cases/33..39` run the features (`{expr}` in asm, register indexing, multi-declaration `for`, union / designated, bit-fields, shadow registers, `inline` against the same program without the keyword).
* `tests/forward.py` - values are tracked across forward branches (`if (size == 0) return 0; return size;` compiles to `LD A,H / OR L / RET NZ / LD HL,0 / RET`, no frame, no copy).
* `tests/clobber.py`, `tests/regalloc.py`, `tests/loops.py`, `tests/cmp16.py`, `tests/switch.py`, `tests/autoinline.py`, `tests/promote.py`, `tests/clone.py` - the clobber analysis, pair allocation, loop passes (pointer walks, `DJNZ`, `LDIR` / fill idioms and what must be left alone), the 16 bit compare over every input, jump tables / binary search and leaf expansion; each program must print what `-O0` prints. `tests/fuzzclob.py`, `tests/fuzzcall.py`, `tests/fuzzptr.py`, `tests/fuzzclone.py` are random programs aimed at those passes.
* `tests/report.py` - `--opt-report`: asm unchanged, deterministic, the decisions (applied / rejected / skipped with reasons) and that the pass deltas add up. `tests/costmodel.py`, `tests/costweight.py`, `tests/costloops.py` (`--table`, `--sweep`), `tests/interact.py` (`--check`, `--random N`), `tests/timing.py` - see "Why did the compiler generate this?".
* `tests/regions.py` - footprint and speed of `tests/regions/demo.zz` as `-O0` ... `-O3` and as a mixed build with `#pragma optimize`; the output must be identical.
* `tests/opt.py [--table]` - every case at `-O0` / `-O1` / `-O2` / `-O3` must print the same, dead function removal and `#pragma used` (`tests/opt/*.zz`), a sweep of `if` bodies across the `JR` limit; `tests/run.py -O1|-O2` and `tests/fuzz.py -O1|-O2` run the normal suites optimised.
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
