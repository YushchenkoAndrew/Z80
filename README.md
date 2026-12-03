# Z80 Emulator

A Z80 computer, built twice: as a hand-wired board (Z80, PPI, PIT, RTC, PS/2 keyboard, LCD, UART) and as an
emulator that models the same board, with an IDE around it. You write Z80 assembly (or C for the bundled
compiler, [zazy](#zazy-a-c-compiler-for-this-board)), assemble it, and run it on the emulated board while
watching the CPU, memory, interrupts and peripherals live. The firmware is the same code that runs on the real
board, and the board's schematic is drawn inside the emulator.

Built with [olcPixelGameEngine](https://github.com/OneLoneCoder/olcPixelGameEngine) (UI), Lua 5.4 (configuration
and the schematic) and C++17.

![top](zemulate/assets/img/IMG_2203.JPG)
![bottom](zemulate/assets/img/IMG_2204.JPG)

## Features

- **Emulator window**: Z80 registers, ROM and RAM views, interrupt controller state, keyboard, PPI, PIT,
  RTC, LCD, LEDs, switches and a hex display, each as a movable panel.
- **Vim-style editor** with go-to-definition, macros, and breakpoints you can toggle while the CPU runs.
- **Custom assembler** (one pass over a label table) with a preprocessor (`INCLUDE`, `MACRO`, `DEFINE`,
  `IFDEF` with logic operators) and a **disassembler** that follows the program counter.
- **CPU on its own thread** with a configurable clock (`CLOCK` in `config.lua`, `0` = as fast as possible).
- **Device bus**: each chip is a `Device` with `Read` / `Write`; the bus decodes memory and I/O addresses
  like the board does (see below).
- **Schematic window**: the whole board is drawn from a Lua file, wires are routed automatically on a grid,
  light up with live signals, and parts can be dragged.
- **Menus** (`Shift+?`) in the file tree and schematic windows.
- **zazy**: a C compiler that emits code in this project's assembler dialect, usable on its own or embedded
  in the emulator.
- **Test harness** for the assembly libraries (pytest + a Python model of the board) and for the compiler.

## The board

|          |                                                                              |
| -------- | ---------------------------------------------------------------------------- |
| CPU      | Zilog Z80, 4 MHz (32 MHz oscillator through a divide-by-8 counter)           |
| ROM      | W27C512, 64 KB, bank selected by PPI port B bits 0-1; visible at `0000-3FFF` |
| SRAM     | IMS1423 at `4000-5FFF`; HY62256A (32 KB) at `8000`                           |
| RTC      | MC146818 at `6000` (own crystal, wait-state logic on the board)              |
| EEPROM   | KM28C17 at `C000` (not emulated yet, reads as 0)                             |
| PPI      | KR580VV55A (8255)                                                            |
| PIT      | KR580VI53 (8253), clocked at 500 kHz (CLK / 8)                               |
| UART     | SCN2661 with a 4.9152 MHz baud clock (emulation is a TODO)                   |
| Keyboard | PS/2, scan code set 2                                                        |
| Other    | character LCD, 7-segment display, LEDs, switches, buzzer                     |

### Address map

Memory, decoded by `D11` (A15:A14, then A13:A12 inside `4000-7FFF`):

| range       | select        | device            |
| ----------- | ------------- | ----------------- |
| `0000-3FFF` | MEM0          | ROM               |
| `4000-5FFF` | MEM10 / MEM11 | SRAM              |
| `6000-6FFF` | MEM12         | RTC               |
| `7000-7FFF` | MEM13         | unmapped          |
| `8000-BFFF` | MEM2          | SRAM (`RAM_ADDR`) |
| `C000-FFFF` | MEM3          | EEPROM            |

I/O ports, decoded by `D9` / `D10` (A4..A7):

| port        | device                                                    |
| ----------- | --------------------------------------------------------- |
| `0x10`      | hex display                                               |
| `0x20-0x23` | PPI                                                       |
| `0x30`      | UART                                                      |
| `0x40`      | keyboard (reading it acknowledges the keyboard interrupt) |
| `0x50`      | interrupt status (read) / interrupt mask (write)          |
| `0x80-0x83` | PIT                                                       |

PPI port C is the board's control bus: `C0`/`C1` gate the PIT counters (`C1` gates **both** timers),
`C2`/`C3` are RTC strobes and `C4..C6` select one of seven peripherals through a decoder (`C4` alone enables
the LCD).

### Interrupts

The firmware runs in **IM 1**: every interrupt jumps to `RST 38h`, which reads the status port (`0x50`) and
dispatches. Eight sources, each with a mask bit:

| bit  | source        | mask   |
| ---- | ------------- | ------ |
| 7    | PS/2 keyboard | `0x80` |
| 6    | UART RxRDY    | `0x40` |
| 5    | UART TxRDY    | `0x20` |
| 4    | RTC           | `0x10` |
| 3    | PIT counter 1 | `0x08` |
| 2    | PIT counter 2 | `0x04` |
| 1, 0 | not used yet  |        |

Each source has its own SR latch on the board. The mask gates the request **before** the latch, so a masked
source is never latched. The status port and the INT line are not gated. The latch is cleared by an
acknowledge strobe: reading the keyboard port for bit 7, and any access to `0x80-0x8F` for bits 3 and 2
(both timers at once). Handlers must preserve `B` and `C`.

## Repository layout

```
assets/
  lib/         assembly libraries: Init, EventLoop, Timer, Keyboard, Lcd, RTC, Hex, Printf,
               Buffer, FileSystem, Command, Utils, ASCII, Defs, utils/{Math,String,Message,Adapter}
  src/DoS/     the DoS demo shell (Main.z80)
  test/        hardware test programs: LCD, Timer, RTC, UART
  blueprint/   reference listings
  img/         screenshots
  schematic.lua  the board schematic (parts, positions, wiring)
src/Bus/       emulated devices: Bus, Cpu, IRQ, PIT, PPI, RTC, Keyboard, Lcd, Led, Switch, Hex, Memory
               and the schematic window: Schematic, Router, Library (chip shapes), Datasheet (pin lists)
src/Interpreter/  assembler front end: Reader (INCLUDE, MACRO, DEFINE, IFDEF), Preprocessor (macro expansion), ...
zazy/          the zazy compiler (a git submodule or a copy of its folder), see its own README
include/       LuaScript.h and other small headers
```

## Assembly dialect

- Labels: `@PUBLIC:` (exported), `_FUNCTION:`, `.LOCAL:` (scoped to the enclosing label).
- Relative jumps need an explicit offset: `JR NZ, label-$`. Without `-$` the operand is used as a raw displacement.
- `;` starts a comment. `EQU` defines a constant.
- `RST 0x10` prints a character on the LCD.

### Preprocessor

The preprocessor works on the text before the assembler sees it. `DEFINE`, `UNDEFINE`, `IFDEF`, `IFNDEF` and
`ENDIF` must start a line (blanks before them are fine). Lines that a directive or a false block takes away stay as
empty lines, so line numbers in messages are still right.

| directive                      | meaning                                                              |
| ------------------------------ | -------------------------------------------------------------------- |
| `INCLUDE "file"`               | paste another file here (the path is relative to the including file) |
| `MACRO NAME a, b` ... `ENDM`   | define a macro, call it with `NAME 1, 2` at the start of a line      |
| `DEFINE NAME`                  | define a name (a value after it is accepted and ignored)             |
| `UNDEFINE NAME`                | remove a name                                                        |
| `IFDEF condition` ... `ENDIF`  | keep the lines in between only when the condition is true            |
| `IFNDEF condition` ... `ENDIF` | the same, when the condition is false                                |

```
MACRO WAIT n
    LD B, n
wait\@:                         ; \@ is a different suffix at every call (wait_1, wait_2, ...)
    HALT
    DJNZ wait\@-$
ENDM

DEFINE DEBUG
DEFINE LOGGING

IFDEF DEBUG && IFDEF LOGGING
    WAIT 10
ENDIF
```

A condition is made of names (true when they were `DEFINE`d; `IFDEF NAME` inside a condition means the same as
`NAME`) and these operators, from the strongest to the weakest:

| operator | meaning     | example    |
| -------- | ----------- | ---------- |
| `!` `~`  | NOT         | `!A`, `~A` |
| `&`      | bitwise AND | `A & B`    |
| `^`      | bitwise XOR | `A ^ B`    |
| `\|`     | bitwise OR  | `A \| B`   |
| `&&`     | logical AND | `A && B`   |
| `\|\|`   | logical OR  | `A \|\| B` |

Parentheses group. Every name is 0 or 1, so `~A` is the same as `!A`. `IFNDEF` negates the whole condition.
Conditions nest. Names defined with `DEFINE` stay defined in the files that are `INCLUDE`d afterwards and in the
file that included them. There is no `ELSE`.

Conditionals are evaluated where they are read, also inside a `MACRO` body (when the macro is defined, not when it
is called). `INCLUDE`, `DEFINE` and `MACRO` inside a false block are ignored.

## Firmware

| file                            | purpose                                                                 |
| ------------------------------- | ----------------------------------------------------------------------- |
| `Init.z80`                      | reset, IM 1 setup, `RST 38h` dispatcher, stack at `5FFF`                |
| `EventLoop.z80`                 | priority queue of tasks (`0x4400`, up to 85) and the timer task buffers |
| `Timer.z80`                     | timer tasks on PIT counters 1 and 2 (period, repeat count, handler)     |
| `Keyboard.z80`                  | PS/2 set 2 state machine, caps lock, ctrl-c                             |
| `Lcd.z80`, `Hex.z80`            | LCD and 7-segment output                                                |
| `RTC.z80`                       | MC146818 read, set time, alarm                                          |
| `Printf.z80`, `Buffer.z80`      | formatted output and the input buffer                                   |
| `FileSystem.z80`, `Command.z80` | tiny file system and the command interpreter                            |

The interrupt lock (`_INTR_LOCK` / `_INTR_UNLOCK`) is a nesting counter: `DI` on the first lock, `EI` when
the count returns to zero.

## Configuration (`config.lua`)

```lua
WIDTH = 840; HEIGHT = 514; PIXELS = 1
CLOCK  = 0                                  -- 0 = full speed, otherwise nanoseconds per clock
SOURCE = "assets/src/DoS/Main.z80"          -- program to load

PANELS = { {                                -- one table per layout: window name = { x, y, width, height }
  filesystem = { x = 0, y = 0, width = 140, height = HEIGHT - 35 },
  editor     = { x = WIDTH - 700, y = 0, width = 490, height = HEIGHT - 35, selected = true },
  schematic  = { x = 0, y = 0, width = WIDTH, height = HEIGHT - 35 },
} }

SCHEMATIC = "assets/schematic.lua"                -- the schematic file (see below)
SCHEMATIC_LAYOUT = { D54 = { x = 80, y = 30 } }   -- positions of dragged parts, they win over at(...)
```

## Schematic window

The schematic of the board (transcribed from the hand-drawn one) is drawn inside the emulator, from
`assets/schematic.lua`. Wires light up with the live signals of the emulated board.

| input                         | action                                           |
| ----------------------------- | ------------------------------------------------ |
| mouse wheel                   | zoom                                             |
| right / middle drag           | pan                                              |
| left drag on a part           | move it (edit mode)                              |
| click a wire                  | keep it highlighted                              |
| `H J K L`, `=` `-`, `0` / `F` | pan, zoom, fit                                   |
| `E`                           | edit mode on / off                               |
| `R`                           | reload from Lua                                  |
| `Shift+?`                     | menu: print moved parts / all parts, reset, snap |

### Describing the board (`assets/schematic.lua`)

What a chip looks like and what pins it has comes from its datasheet (found by name, `Bus::Datasheets`); the Lua
file only says which chips are on the board, where they are and what is connected. It starts with a small toolbox
and then lists the board in sections (reset and clock, CPU, I/O decode, memory, PPI, PIT, RTC, interrupts, UART).

| call                                          | meaning                                                                              |
| --------------------------------------------- | ------------------------------------------------------------------------------------ |
| `part("K155LL1", "D5", "D7=text")`            | which chips are on the board: a datasheet name, then ids (`id=text` adds a title)    |
| `at("D5", x, y)`                              | where a chip is, in pixels                                                           |
| `net("RD", { pins = {...}, routes = {...} })` | a net: its name, its pins and the routes drawn between them                          |
| `wire("RD", "D1.RD", "D2.OE")`                | short form: a route from the first pin to each of the others                         |
| `wire("_W1", "D5.Y=D7.A D5.Y=D8.B")`          | short form with `pin=pin` pairs; a name that starts with `_` is just an internal one |
| `tags("D1", "RD WR A0..15 CS=IO2")`           | a net with a single pin (a stub with its name) on many pins of one chip              |
| `note(x, y, "text")`                          | free text on the sheet                                                               |

```lua
part("K155ID4", "D9");  at("D9", 400, 400)
tags("D9", "A=A4 B=A5 D=A6 D0=IO0 D1=IO1")     -- PIN=NET renames, A0..15 and Q0..7=IE0..7 are ranges
wire("A6", "D9.D=D9.E")                        -- a wire inside the chip, in the net A6
wire("_W16d", "D16d.Y=D9.S2 D9.S1=D9.S2")      -- no name of its own: any name that starts with _ will do
```

- Pin names may be written with or without the datasheet marks: `D5.<A`, `D5.A>` and `D5.A` are the same pin.
- Net names are the signal names from the drawing (`RD`, `IO8`, `INT7`, `/RESET`, ...). The same names are used
  for live signals in C++.
- A part that has no position is parked in a column to the right. Drag parts in the viewer, then paste the block
  printed by _Layout > Print moved parts_ into `SCHEMATIC_LAYOUT` in `config.lua` or at the end of the schematic file
  (it wins over `at(...)`).
- When the file is loaded, unknown part types, parts and pins, and pins that are in two nets, are printed on
  stderr.

### How it is drawn

- Wires are routed automatically on a grid (the dots you see, one every 14 px) and only turn at grid points.
  Wires that belong together share their path, and a dot marks a junction.
- A pin that only has a wire gets a short lead, so chips can sit close to each other. A pin with a name (a tag)
  gets a longer lead with the name at its end.
- A pin can have both: the line goes on past the pin, the name stands at its end and a wire joins the line
  anywhere along it.
- When a wire of another net has to cross in front of a name, the line grows and the name moves forward past it.
- The scene is built on a worker thread, so loading or reloading never stops the UI.

### Live signals

```cpp
sch->BindBit("INT7", [] { return Registry::IRQ->Read(0, true); }, 7, /*activeLow=*/true);
sch->Strobe("IO8");      // once, on the UI thread
sch->Hit("IO8");         // from the bus, on any thread: lights the wire for ~30 frames
```

## zazy: a C compiler for this board

`zazy` reads a C subset and writes a `.z80` file in this assembler's dialect. The output reads like hand-written
code: it follows the project's register conventions, uses `RST 0x10` for characters and the console and LCD
routines of the firmware, and links against `Init.z80`. `void setup()` becomes `SETUP` and `void main()` becomes
`MAIN` (the event loop calls it repeatedly).

```
make                                     # in lib/zazy: builds ./zazy and tools/z80run (a headless Z80 used by the tests)
./zazy -o hello.z80 hello.zz
./zazy --bare -o t.z80 t.zz              # own reset code, output on port 0x00 (for tests)
```

```
foo.zz --> Preprocessor --> Lexer/Parser --> Sema (types, folding) --> CodeGen --> foo.z80
```

- **Language**: integer types (`uint8_t`, `uint16_t`, `int8_t`, `int16_t`), `float_16t` / `float_24t` (software
  floating point with `sin`, `cos`, `sqrt`, `pow`, ...), pointers, arrays, structs, enums, `typedef`, function
  pointers, `switch`, `goto`, a preprocessor (`#include`, `#define`, `#if` / `#ifdef` / ...), inline `asm { }`,
  `__at(addr)` for memory mapped I/O.
- **Firmware integration**: `extern ... asm("@LABEL", in(), out(), clobber())` binds a C declaration to a
  hand-written routine, and `interrupt void f()` saves what the handler touches. `lib/zazy.zh` has the bindings
  of the firmware (`putc`, `puts`, `lcd_init`, `event_push`, `stdin_get`, ...).
- **Fast arithmetic**: constant multiplications and divisions are unrolled, and the multiply / divide / float
  routines are assembled only when the program calls them. The generated file defines the routines it used
  (`DEFINE F24_MUL`) and includes `lib/MATH.z80`, which is a set of `IFDEF NAME ... ENDIF` blocks, so this needs
  the preprocessor above. In your own assembly write `DEFINE F24_SIN` + `INCLUDE`, or `DEFINE MATH_ALL` for
  everything.
- **Not supported**: `double` / `long`, varargs, bit-fields, `union`, structs passed by value, more than three
  register parameters.
- **In the emulator**: zazy is also a library with one header (`api/zazy/zazy.h`) and no `-I` of its own, so the
  emulator can compile `.zz` files from a task thread (`compileFile` / `compileText` return the assembly text and the
  error messages as data). `examples/embed` in the zazy folder shows the change to `App::Compile` and the Makefile.

See [`lib/zazy/README.md`](lib/zazy/README.md) for the options, the calling convention, the floating point
library and the differences from ISO C.

## Testing

The assembly libraries run on a Python model of the board (random RAM, interrupt injection, register and
stack checks) after a translation to sjasmplus.

```
pip install pytest z80
SJASMPLUS=/path/to/sjasmplus ./run.sh          # z80-lib-tests/
```

The board model has three bus modes: `hardware` (how the schematic behaves, default), `emulator` (the current
`Bus.cpp`) and `legacy` (the first `Bus.h`), so the same firmware test shows where the emulator and the board
differ.

zazy has its own tests (`ZAZY_ASM=/path/to/assembler make test` in `lib/zazy`): feature programs with the expected
output in the source, exhaustive checks of the multiply, divide and float routines against Python, random
expression programs, and checks that the compiler's output works on top of this project's `Init.z80` and
keyboard library (`tests/initmode.py ASSETS_DIR`, run it after every library update).

## Known limitations

- The UART is not emulated (`0x30`) and neither is the EEPROM at `C000`.
- `PIT.h` quirks: output starts high, so the first gated tick raises a request, and a counter that was never
  loaded fires on every tick.
- The emulator latches an interrupt request even when it is masked and acknowledges only `0x81` / `0x82`;
  the board masks first and acknowledges on any access to `0x80-0x8F`.
- The real PS/2 receiver holds one byte; the emulator's keyboard has a lossless FIFO.
- The schematic is complete except for a few parts of the drawing that could not be read: the RTC acknowledge
  path and wait-state logic, the PS/2 receiver gates, the sources of `INT1` / `INT0`, a few memory chip enables
  and the polarity of some `INTn` inputs.
- Assembler: a `JR` whose target is out of range is truncated without an error (use `JP`), a duplicate label
  silently replaces the first one, `LD SP,(nn)` and `ADD IX,HL` are encoded wrongly, there is no `SLL`, and
  `INCLUDE` / `MACRO` / `ENDM` are also recognised inside labels and strings. zazy works around all of these.
- The preprocessor has no `ELSE`.

## Build

Needs a C++17 compiler, olcPixelGameEngine, and Lua 5.4 static libraries in `lua54/{win32,linux,emsc}`
(the browser build uses Emscripten).

```
make run        # builds the emulator and starts it
```

<!-- TODO: add the exact build command for the browser build (emcc) here. -->
