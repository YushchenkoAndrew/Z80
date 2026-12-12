# The cost model: what it measures, and where it is wrong

Four numbers are kept apart. Mixing them is how a wrong choice looks right.

| number | where | meaning |
|---|---|---|
| static size | `Opt::bytesOf`, `InsUtil::size` | bytes of the instruction, before `relax()` (branches are the short JR form) |
| single execution T | `Opt::weighted(v, &b, once=true)` | T of one pass over the code, loops counted once |
| loop weighted T | `Opt::weighted(v, &b)` | what the optimiser compares: code in a loop x8, inside two loops x64 |
| measured T | `tools/z80run` | the real run on the emulator |

`--opt-report` prints the first three (`estimated`), never the fourth. `tests/costloops.py --table` prints the third next to the fourth.

## Instruction level (checked by `tests/costmodel.py`, 186 forms, 0 wrong)

Model T and bytes against the assembler's bytes, the emulator's T, and the Zilog manual. Policies, not errors:

- A conditional jump, call or return counts as taken half the time: (taken + not taken + 1) / 2 (9 forms).
- A repeating block instruction (LDIR, LDDR, CPIR, ...) counts one iteration (21 T). A run of n bytes really costs 21n - 5 (3 forms).
- Branches are costed as the short JR form. `relax()` may widen one to JP (10 T, 3 bytes) later; the estimate is not redone.

The audit found 42 wrong entries, all fixed: IX/IY forms (PUSH/POP IX 15/14, ADD IX,rr 15, INC/DEC IX 10, EX (SP),IX 23 and 2 bytes, JP (IX) 8 T
and 2 bytes), rotates and BIT/SET/RES on (HL) and (IX+d), RLD/RRD 18, LDI/LDD/CPI/CPD 16, IN/OUT 11/12, LD A,I 9, RETI 14, EX AF,AF' 4, CALL cc 14,
the undocumented IXH/IYL ops. The only change in generated code in 368 test compiles: `17_recursion_params` -O3 now clones `f3` for a constant
argument (654 -> 636 bytes, 72185 -> 72063 T measured).

## Loop weight (checked by `tests/costweight.py`, `tests/costloops.py`)

Right: several jumps back to one label are one loop; a forward branch or an early exit adds nothing; sequential loops are x8 each; DJNZ closes a loop.

Known inaccuracies. None is fixed, each is on purpose or has no evidence for a fix:

1. **x8 is not a trip count.** A loop that runs once, twice or 250 times is weighted 8. Trip-count analysis was not added (no evidence that it pays).
   `costloops.py --sweep` (106 programs): the model chooses the slower variant in 12.
   - trip count 1: promotion looks good (x8 on the saved loads) but costs the set-up and write-back once (+8 .. +50 T);
   - a body with a branch, trip count <= 3: the estimate gives the whole body x8, the measured loop runs half of it;
   - `x ^= i; big += x` at trip count >= 32: promotion wins by 5..6 % measured, the model says it loses (the spill costs are x8, the saved loads are x8, but the real count is 32+).
   The wrong choices cost at most a few percent, and only at the ends of the trip-count range. At 4..16 the model chose right in every program.
2. **The third nesting level counts as the second** (x64, the real ratio would be x512).
3. **A call is 17 T** (+ the argument set-up). The body of the callee is not in the loop around the call (a call in a loop: the model says 241, the run says 1005).
4. **Recursion and jump tables are not loops.** A loop made by a computed jump, or by the function calling itself, is x1.
5. **LDIR counts one iteration.** A 64 byte copy is 21 in the model, 1396 on the emulator. Comparing LDIR to a loop of the same bytes is therefore
   in favour of LDIR in the estimate by a large factor; it is right in the measurement too, so this is the error that does no harm.
6. **Before `relax()`.** A branch that later becomes JP costs 2 T and 1 byte more than estimated.
7. **Estimated T is the same order as the measurement, not equal**: measured / weighted is 1.4 .. 2.0 for loops of 16 rounds (x8 against 16 real rounds),
   0.3 for nested 4 x 4 (x64 against 16). Only the order of two variants is meaningful, never the absolute number.
