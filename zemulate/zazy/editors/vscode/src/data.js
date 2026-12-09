'use strict';

const KEYWORD_DOCS = {
  interrupt: 'Function qualifier. Saves every register pair the body can touch (`AF BC DE HL IY`, plus `IX` when needed) and restores them before `RET`. Meant for handlers called by the `RST38` dispatcher / event loop. Combine with `asm("@LABEL")` to name the entry point.',
  volatile: 'Qualifier. Every access to the object really happens, in the order written, at every `-O` level: a read is never dropped, merged or answered from a register, a store is never removed. For memory mapped hardware (`volatile uint8_t port __at(0x7000);`, `volatile uint8_t* p`, a `volatile` struct member).',
  inline: 'A function whose body is one `return expr;` (or one expression statement, or nothing for `void`) is expanded at its calls: no `CALL`, no frame. Anything else stays an ordinary function. `static inline` costs nothing when unused.',
  union: '`union U { uint8_t b[2]; uint16_t w; };` every member starts at offset 0, the size is the largest member. An unnamed `union { ... };` inside a struct makes its members members of the struct. `{ .w = 1 }` picks the member to initialise.',
  naked: 'Function qualifier. No prologue / epilogue, no `RET` is added: the body (usually `asm { ... }`) does everything.',
  asm: '`asm { ... }` raw Z80 asm. `{name}` expands to the operand of a C variable (`IX+3` for a local, `_name` for a global, the label for a function), so write `({x})` for a memory operand.\n\nAfter a function declarator: `asm("@LABEL", in(HL, A), out(HL), clobber(AF, DE))` binds an `extern` to a hand written routine; on a definition `asm("@LABEL")` only names the label.',
  __at: '`uint8_t port __at(0x7000);` pins a global to an address (memory mapped I/O), no storage is allocated.',
  extern: 'Declares something defined elsewhere. For functions combine with `asm("@LABEL", in(...), out(...), clobber(...))` to call a routine from your asm libraries.',
  static: 'Private to the file that declares it, headers included: another file cannot use it (`\'name\' is static in <file>`), and two files may each have a `static` of the same name. An unused `static` function is not emitted (also at `-O0`). `static inline` is expanded at its calls.',
  const: 'Read only. Initialised `const` globals live in ROM.',
  sizeof: 'Size in bytes. Structs are packed, pointers are 2 bytes.',
  typedef: 'Names a type, also function pointer types: `typedef void (*task_t)(void);`.',
  goto: 'Jump to a label in the same function.',
  uint8_t: 'Unsigned 8 bit integer (register `A`).',
  int8_t: 'Signed 8 bit integer (register `A`).',
  uint16_t: 'Unsigned 16 bit integer (register pair `HL`).',
  int16_t: 'Signed 16 bit integer (register pair `HL`).',
  float_24t: 'Software float, 3 bytes: sign, 7 bit exponent (bias 63), 16 bit fraction. ~5 digits, range 2^-62 .. 2^64, exactly rounded `+ - * /`. Passed in `A:HL` (second parameter `C:DE`). Literals `1.5`, `2e3`, `1.0f`. NaN compares below everything.',
  float_16t: 'IEEE 754 binary16 in `HL` (second parameter `DE`): ~3 digits, 6.1e-5 .. 65504, subnormals flush to 0. Literal suffix `h`: `0.5h`. Computed through `float_24t` and rounded when stored.',
  char: 'Alias of `uint8_t`.', short: 'Alias of `int16_t`.', int: 'Alias of `int16_t`.',
  void: 'No value.',
};

const DIRECTIVES = ['include', 'define', 'undef', 'if', 'ifdef', 'ifndef', 'elif', 'else', 'endif', 'pragma once', 'pragma define', 'pragma asm', 'pragma optimize O0', 'pragma optimize O1', 'pragma optimize O2', 'pragma optimize O3', 'pragma optimize O2 on', 'pragma optimize O2 off', 'pragma optimize default', 'pragma used', 'pragma reg IY', 'pragma reg IYL', 'pragma reg IYH', "pragma reg BC'", "pragma reg DE'", "pragma reg HL'", "pragma reg B'", "pragma reg C'", "pragma reg D'", "pragma reg E'", "pragma reg H'", "pragma reg L'", 'error', 'warning'];

const MNEMONICS = ('ADC ADD AND BIT CALL CCF CP CPD CPDR CPI CPIR CPL DAA DEC DI DJNZ EI EX EXX HALT IM IN INC IND INDR INI INIR JP JR ' +
  'LD LDD LDDR LDI LDIR NEG NOP OR OTDR OTIR OUT OUTD OUTI POP PUSH RES RET RETI RETN RL RLA RLC RLCA RLD RR RRA RRC RRCA RRD RST SBC SCF ' +
  'SET SLA SRA SRL SUB XOR').split(' ');
const MNEMONIC_DOCS = {
  LD: 'Load', ADD: 'Add', ADC: 'Add with carry', SUB: 'Subtract', SBC: 'Subtract with carry', AND: 'Logical AND', OR: 'Logical OR', XOR: 'Logical XOR',
  CP: 'Compare with A', INC: 'Increment', DEC: 'Decrement', PUSH: 'Push register pair', POP: 'Pop register pair', CALL: 'Call subroutine',
  RET: 'Return', JP: 'Jump (absolute)', JR: 'Jump relative (-126..+129). `JR cc, label-$` in this assembler, an out of range target is NOT reported',
  DJNZ: 'Decrement B, jump relative if not zero', RST: 'Restart (call of 0x00 0x08 .. 0x38)', EX: 'Exchange', EXX: 'Exchange BC DE HL with the shadow set',
  LDIR: 'Copy BC bytes from (HL) to (DE), incrementing', LDDR: 'Copy BC bytes from (HL) to (DE), decrementing', IN: 'Read from a port', OUT: 'Write to a port',
  DI: 'Disable interrupts', EI: 'Enable interrupts', HALT: 'Stop until an interrupt', NOP: 'No operation', CPL: 'Complement A', NEG: 'Negate A',
  SLA: 'Shift left arithmetic', SRA: 'Shift right arithmetic', SRL: 'Shift right logical', RLA: 'Rotate A left through carry', RRA: 'Rotate A right through carry',
  BIT: 'Test a bit', SET: 'Set a bit', RES: 'Reset a bit', DAA: 'Decimal adjust A', SCF: 'Set carry', CCF: 'Complement carry', RETI: 'Return from interrupt', RETN: 'Return from NMI',
};
const REGISTERS = ['A', 'B', 'C', 'D', 'E', 'H', 'L', 'AF', 'BC', 'DE', 'HL', 'IX', 'IY', 'SP'];
const ASM_DIRECTIVES = ['ORG', 'EQU', 'DB', 'DW', 'DS', 'INCLUDE'];

module.exports = { KEYWORD_DOCS, DIRECTIVES, MNEMONICS, MNEMONIC_DOCS, REGISTERS, ASM_DIRECTIVES };
