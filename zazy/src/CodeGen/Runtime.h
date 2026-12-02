#pragma once
#include "src/Utils/Utils.h"

namespace Zazy {

/**
 * Small asm routines the generated code calls when an operation has no inline form. They are
 * written in the same style as lib/utils/Math.z80 and only emitted when something uses them.
 *
 * Why not just call @MUL16x8 / @DIV8 / @DIV16x8 from the existing Math.z80? Those are used
 * wherever they are correct (see CodeGen::genMul / genDivMod), but:
 *   - @MUL16x8 adds the carry of every partial sum into its multiplier register, so a product
 *     that does not fit 16 bits corrupts the remaining multiplier bits (C `*` must wrap),
 *   - @DIV16x8 keeps the running remainder in an 8 bit register, which overflows when the divisor
 *     is 128 or more (@DIV8 is exact for the whole 8 bit range).
 */
struct Runtime {
  struct Routine { std::string text; std::vector<std::string> needs; };

  static const std::map<std::string, Routine>& table() {
    static const std::map<std::string, Routine> t = {
      { "@ZZ_MUL8", { R"(;;
;; proc ZZ_MUL8(...regs) -> reg A;
;;   reg A  -- as defined, A * E (low 8 bits)
;;   reg BC -- unaffected
;;   reg DE -- destroyed
;;   reg HL -- unaffected
;; Unrolled shift-and-add, the multiplier is consumed from its top bit.
@ZZ_MUL8:
  LD D, A    ; Multiplicand
  XOR A      ; Reset product
  SLA E      ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL8_0-$
  ADD A, D   ; Add multiplicand to product
@ZZ_MUL8_0:
  ADD A, A   ; Product << 1
  SLA E      ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL8_1-$
  ADD A, D   ; Add multiplicand to product
@ZZ_MUL8_1:
  ADD A, A   ; Product << 1
  SLA E      ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL8_2-$
  ADD A, D   ; Add multiplicand to product
@ZZ_MUL8_2:
  ADD A, A   ; Product << 1
  SLA E      ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL8_3-$
  ADD A, D   ; Add multiplicand to product
@ZZ_MUL8_3:
  ADD A, A   ; Product << 1
  SLA E      ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL8_4-$
  ADD A, D   ; Add multiplicand to product
@ZZ_MUL8_4:
  ADD A, A   ; Product << 1
  SLA E      ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL8_5-$
  ADD A, D   ; Add multiplicand to product
@ZZ_MUL8_5:
  ADD A, A   ; Product << 1
  SLA E      ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL8_6-$
  ADD A, D   ; Add multiplicand to product
@ZZ_MUL8_6:
  ADD A, A   ; Product << 1
  SLA E      ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL8_7-$
  ADD A, D   ; Add multiplicand to product
@ZZ_MUL8_7:
  RET
)", {} } },

      { "@ZZ_MUL8W", { R"(;;
;; proc ZZ_MUL8W(...regs) -> reg HL;
;;   reg A  -- unaffected, first factor
;;   reg BC -- unaffected
;;   reg DE -- as defined, E is the second factor, D destroyed
;;   reg HL -- A * E (full 16 bit product)
;; The multiplier lives in the high half of HL and is shifted out by ADD HL,HL while the
;; product grows in the low half (the unrolled H_Times_E scheme).
@ZZ_MUL8W:
  LD H, A    ; Multiplier
  LD L, 0
  LD D, 0    ; DE = multiplicand
  ADD HL, HL ; Shift, top bit of the multiplier to carry
  JR NC, @ZZ_MUL8W_0-$
  ADD HL, DE ; Add multiplicand to product
@ZZ_MUL8W_0:
  ADD HL, HL ; Shift, top bit of the multiplier to carry
  JR NC, @ZZ_MUL8W_1-$
  ADD HL, DE ; Add multiplicand to product
@ZZ_MUL8W_1:
  ADD HL, HL ; Shift, top bit of the multiplier to carry
  JR NC, @ZZ_MUL8W_2-$
  ADD HL, DE ; Add multiplicand to product
@ZZ_MUL8W_2:
  ADD HL, HL ; Shift, top bit of the multiplier to carry
  JR NC, @ZZ_MUL8W_3-$
  ADD HL, DE ; Add multiplicand to product
@ZZ_MUL8W_3:
  ADD HL, HL ; Shift, top bit of the multiplier to carry
  JR NC, @ZZ_MUL8W_4-$
  ADD HL, DE ; Add multiplicand to product
@ZZ_MUL8W_4:
  ADD HL, HL ; Shift, top bit of the multiplier to carry
  JR NC, @ZZ_MUL8W_5-$
  ADD HL, DE ; Add multiplicand to product
@ZZ_MUL8W_5:
  ADD HL, HL ; Shift, top bit of the multiplier to carry
  JR NC, @ZZ_MUL8W_6-$
  ADD HL, DE ; Add multiplicand to product
@ZZ_MUL8W_6:
  ADD HL, HL ; Shift, top bit of the multiplier to carry
  JR NC, @ZZ_MUL8W_7-$
  ADD HL, DE ; Add multiplicand to product
@ZZ_MUL8W_7:
  RET
)", {} } },

      { "@ZZ_MUL16", { R"(;;
;; proc ZZ_MUL16(...regs) -> reg HL;
;;   reg A  -- destroyed
;;   reg BC -- destroyed
;;   reg DE -- destroyed
;;   reg HL -- as defined, HL * DE (low 16 bits)
;; The factor with the empty high byte becomes the multiplier, so the common small * big
;; case runs 8 steps instead of 16. Every step is ADD HL,HL / ADD A,A / conditional ADD HL,BC.
@ZZ_MUL16:
  LD A, D
  OR A
  JR Z, @ZZ_MUL16_e-$ ; DE < 256: multiplier is E
  LD A, H
  OR A
  JR NZ, @ZZ_MUL16_f-$ ; both bigger than a byte
  EX DE, HL  ; HL < 256: it becomes the multiplier
@ZZ_MUL16_e:
  LD B, H
  LD C, L    ; BC = multiplicand
  LD A, E    ; Multiplier
  LD HL, 0   ; Reset product
  JR @ZZ_MUL16_s-$
@ZZ_MUL16_f:
  LD B, H
  LD C, L    ; BC = multiplicand
  LD HL, 0   ; Reset product
  LD A, D    ; High byte of the multiplier first
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_h0-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_h0:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_h1-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_h1:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_h2-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_h2:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_h3-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_h3:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_h4-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_h4:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_h5-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_h5:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_h6-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_h6:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_h7-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_h7:
  LD A, E    ; then the low byte
  ADD HL, HL ; Product << 1
@ZZ_MUL16_s:
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_l0-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_l0:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_l1-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_l1:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_l2-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_l2:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_l3-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_l3:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_l4-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_l4:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_l5-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_l5:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_l6-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_l6:
  ADD HL, HL ; Product << 1
  ADD A, A   ; Next bit of the multiplier to carry
  JR NC, @ZZ_MUL16_l7-$
  ADD HL, BC ; Add multiplicand to product
@ZZ_MUL16_l7:
  RET
)", {} } },

      { "@ZZ_DIV8", { R"(;;
;; proc ZZ_DIV8(...regs) -> reg D & reg A;
;;   reg A  -- remainder of D / E
;;   reg BC -- unaffected
;;   reg DE -- D is the quotient, E unaffected
;;   reg HL -- unaffected
;; Unrolled restoring division, the quotient bits replace the dividend bits in D.
@ZZ_DIV8:
  XOR A      ; Reset remainder
  SLA D      ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV8_0-$
  INC D      ; Set bit of the quotient
  SUB E
@ZZ_DIV8_0:
  SLA D      ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV8_1-$
  INC D      ; Set bit of the quotient
  SUB E
@ZZ_DIV8_1:
  SLA D      ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV8_2-$
  INC D      ; Set bit of the quotient
  SUB E
@ZZ_DIV8_2:
  SLA D      ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV8_3-$
  INC D      ; Set bit of the quotient
  SUB E
@ZZ_DIV8_3:
  SLA D      ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV8_4-$
  INC D      ; Set bit of the quotient
  SUB E
@ZZ_DIV8_4:
  SLA D      ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV8_5-$
  INC D      ; Set bit of the quotient
  SUB E
@ZZ_DIV8_5:
  SLA D      ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV8_6-$
  INC D      ; Set bit of the quotient
  SUB E
@ZZ_DIV8_6:
  SLA D      ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV8_7-$
  INC D      ; Set bit of the quotient
  SUB E
@ZZ_DIV8_7:
  RET
)", {} } },

      { "@ZZ_DIV16x8", { R"(;;
;; proc ZZ_DIV16x8(...regs) -> reg HL & reg A;
;;   reg A  -- remainder of HL / E
;;   reg BC -- unaffected
;;   reg DE -- unaffected, E = 1..255
;;   reg HL -- quotient
;; Exact for every 8 bit divisor: the remainder is shorter than 8 bits during the first 8 steps; later,
;; when it overflows while shifting, it is for sure bigger than the divisor. A dividend below 256 takes the shorter ZZ_DIV8 path.
@ZZ_DIV16x8:
  LD A, H
  OR A
  JR NZ, @ZZ_DIV16x8_f-$
  PUSH DE
  LD D, L
  CALL @ZZ_DIV8
  LD L, D    ; Quotient
  POP DE
  RET
@ZZ_DIV16x8_f:
  XOR A      ; Reset remainder
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_0-$
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_0:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_1-$
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_1:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_2-$
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_2:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_3-$
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_3:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_4-$
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_4:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_5-$
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_5:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_6-$
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_6:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_7-$
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_7:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  JR C, @ZZ_DIV16x8_s8-$ ; Remainder overflowed, it is bigger than the divisor
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_8-$
@ZZ_DIV16x8_s8:
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_8:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  JR C, @ZZ_DIV16x8_s9-$ ; Remainder overflowed, it is bigger than the divisor
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_9-$
@ZZ_DIV16x8_s9:
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_9:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  JR C, @ZZ_DIV16x8_s10-$ ; Remainder overflowed, it is bigger than the divisor
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_10-$
@ZZ_DIV16x8_s10:
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_10:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  JR C, @ZZ_DIV16x8_s11-$ ; Remainder overflowed, it is bigger than the divisor
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_11-$
@ZZ_DIV16x8_s11:
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_11:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  JR C, @ZZ_DIV16x8_s12-$ ; Remainder overflowed, it is bigger than the divisor
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_12-$
@ZZ_DIV16x8_s12:
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_12:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  JR C, @ZZ_DIV16x8_s13-$ ; Remainder overflowed, it is bigger than the divisor
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_13-$
@ZZ_DIV16x8_s13:
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_13:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  JR C, @ZZ_DIV16x8_s14-$ ; Remainder overflowed, it is bigger than the divisor
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_14-$
@ZZ_DIV16x8_s14:
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_14:
  ADD HL, HL ; Next bit of the dividend to carry
  RLA        ; and into the remainder
  JR C, @ZZ_DIV16x8_s15-$ ; Remainder overflowed, it is bigger than the divisor
  CP E       ; Check if remainder < divisor
  JR C, @ZZ_DIV16x8_15-$
@ZZ_DIV16x8_s15:
  SUB E
  INC L      ; Set bit of the quotient
@ZZ_DIV16x8_15:
  RET
)", {"@ZZ_DIV8"} } },

      { "@ZZ_DIVU16", { R"(;;
;; proc ZZ_DIVU16(...regs) -> reg HL & reg DE;
;;   reg A  -- destroyed
;;   reg BC -- unaffected
;;   reg DE -- as defined, remainder of HL / DE
;;   reg HL -- as defined, quotient of HL / DE
;; A divisor below 256 goes to ZZ_DIV16x8. Otherwise the quotient has 8 bits only and the high
;; byte of the dividend is smaller than the divisor, so 8 steps are enough.
@ZZ_DIVU16:
  LD A, D
  OR A
  JR NZ, @ZZ_DIVU16_b-$
  CALL @ZZ_DIV16x8
  LD E, A    ; Remainder, D is 0 already
  RET
@ZZ_DIVU16_b:
  LD A, L    ; Low byte of the dividend, the quotient bits will replace it
  LD L, H
  LD H, 0    ; Remainder = high byte of the dividend
  ADD A, A   ; Next bit of the dividend to carry
  ADC HL, HL ; into the remainder
  JR C, @ZZ_DIVU16_o0-$ ; Remainder overflowed, it is bigger than the divisor
  SBC HL, DE ; Carry is clear here
  JR NC, @ZZ_DIVU16_k0-$ ; Divisor fits
  ADD HL, DE ; Restore remainder
  JR @ZZ_DIVU16_0-$
@ZZ_DIVU16_o0:
  OR A
  SBC HL, DE
@ZZ_DIVU16_k0:
  INC A      ; Set bit of the quotient
@ZZ_DIVU16_0:
  ADD A, A   ; Next bit of the dividend to carry
  ADC HL, HL ; into the remainder
  JR C, @ZZ_DIVU16_o1-$ ; Remainder overflowed, it is bigger than the divisor
  SBC HL, DE ; Carry is clear here
  JR NC, @ZZ_DIVU16_k1-$ ; Divisor fits
  ADD HL, DE ; Restore remainder
  JR @ZZ_DIVU16_1-$
@ZZ_DIVU16_o1:
  OR A
  SBC HL, DE
@ZZ_DIVU16_k1:
  INC A      ; Set bit of the quotient
@ZZ_DIVU16_1:
  ADD A, A   ; Next bit of the dividend to carry
  ADC HL, HL ; into the remainder
  JR C, @ZZ_DIVU16_o2-$ ; Remainder overflowed, it is bigger than the divisor
  SBC HL, DE ; Carry is clear here
  JR NC, @ZZ_DIVU16_k2-$ ; Divisor fits
  ADD HL, DE ; Restore remainder
  JR @ZZ_DIVU16_2-$
@ZZ_DIVU16_o2:
  OR A
  SBC HL, DE
@ZZ_DIVU16_k2:
  INC A      ; Set bit of the quotient
@ZZ_DIVU16_2:
  ADD A, A   ; Next bit of the dividend to carry
  ADC HL, HL ; into the remainder
  JR C, @ZZ_DIVU16_o3-$ ; Remainder overflowed, it is bigger than the divisor
  SBC HL, DE ; Carry is clear here
  JR NC, @ZZ_DIVU16_k3-$ ; Divisor fits
  ADD HL, DE ; Restore remainder
  JR @ZZ_DIVU16_3-$
@ZZ_DIVU16_o3:
  OR A
  SBC HL, DE
@ZZ_DIVU16_k3:
  INC A      ; Set bit of the quotient
@ZZ_DIVU16_3:
  ADD A, A   ; Next bit of the dividend to carry
  ADC HL, HL ; into the remainder
  JR C, @ZZ_DIVU16_o4-$ ; Remainder overflowed, it is bigger than the divisor
  SBC HL, DE ; Carry is clear here
  JR NC, @ZZ_DIVU16_k4-$ ; Divisor fits
  ADD HL, DE ; Restore remainder
  JR @ZZ_DIVU16_4-$
@ZZ_DIVU16_o4:
  OR A
  SBC HL, DE
@ZZ_DIVU16_k4:
  INC A      ; Set bit of the quotient
@ZZ_DIVU16_4:
  ADD A, A   ; Next bit of the dividend to carry
  ADC HL, HL ; into the remainder
  JR C, @ZZ_DIVU16_o5-$ ; Remainder overflowed, it is bigger than the divisor
  SBC HL, DE ; Carry is clear here
  JR NC, @ZZ_DIVU16_k5-$ ; Divisor fits
  ADD HL, DE ; Restore remainder
  JR @ZZ_DIVU16_5-$
@ZZ_DIVU16_o5:
  OR A
  SBC HL, DE
@ZZ_DIVU16_k5:
  INC A      ; Set bit of the quotient
@ZZ_DIVU16_5:
  ADD A, A   ; Next bit of the dividend to carry
  ADC HL, HL ; into the remainder
  JR C, @ZZ_DIVU16_o6-$ ; Remainder overflowed, it is bigger than the divisor
  SBC HL, DE ; Carry is clear here
  JR NC, @ZZ_DIVU16_k6-$ ; Divisor fits
  ADD HL, DE ; Restore remainder
  JR @ZZ_DIVU16_6-$
@ZZ_DIVU16_o6:
  OR A
  SBC HL, DE
@ZZ_DIVU16_k6:
  INC A      ; Set bit of the quotient
@ZZ_DIVU16_6:
  ADD A, A   ; Next bit of the dividend to carry
  ADC HL, HL ; into the remainder
  JR C, @ZZ_DIVU16_o7-$ ; Remainder overflowed, it is bigger than the divisor
  SBC HL, DE ; Carry is clear here
  JR NC, @ZZ_DIVU16_k7-$ ; Divisor fits
  ADD HL, DE ; Restore remainder
  JR @ZZ_DIVU16_7-$
@ZZ_DIVU16_o7:
  OR A
  SBC HL, DE
@ZZ_DIVU16_k7:
  INC A      ; Set bit of the quotient
@ZZ_DIVU16_7:
  EX DE, HL  ; Remainder to reg DE
  LD H, 0
  LD L, A    ; Quotient to reg HL
  RET
)", {"@ZZ_DIV16x8"} } },

      { "@ZZ_DIVS16", { R"(;;
;; proc ZZ_DIVS16(...regs) -> reg HL & reg DE;
;;   reg A  -- destroyed
;;   reg BC -- destroyed
;;   reg DE -- as defined, remainder of HL / DE (sign of the dividend)
;;   reg HL -- as defined, quotient of HL / DE (truncated to zero)
@ZZ_DIVS16:
  LD A, H
  XOR D
  PUSH AF    ; Save sign of the quotient
  LD A, H
  PUSH AF    ; Save sign of the remainder
  BIT 7, H
  JR Z, @ZZ_DIVS16_a-$
  XOR A      ; Dividend = -Dividend
  SUB L
  LD L, A
  SBC A, A
  SUB H
  LD H, A
@ZZ_DIVS16_a:
  BIT 7, D
  JR Z, @ZZ_DIVS16_b-$
  XOR A      ; Divisor = -Divisor
  SUB E
  LD E, A
  SBC A, A
  SUB D
  LD D, A
@ZZ_DIVS16_b:
  CALL @ZZ_DIVU16
  POP AF     ; Restore sign of the remainder
  ADD A, A
  JR NC, @ZZ_DIVS16_c-$
  XOR A      ; Remainder = -Remainder
  SUB E
  LD E, A
  SBC A, A
  SUB D
  LD D, A
@ZZ_DIVS16_c:
  POP AF     ; Restore sign of the quotient
  ADD A, A
  RET NC
  XOR A      ; Quotient = -Quotient
  SUB L
  LD L, A
  SBC A, A
  SUB H
  LD H, A
  RET
)", {"@ZZ_DIVU16"} } },

      { "@ZZ_ICALL", { R"(;;
;; proc ZZ_ICALL() -> void;
;;   reg IY -- address of the function to call (call through a function pointer)
;;   the other registers carry the arguments, as for a normal call
@ZZ_ICALL:
  JP (IY)
)", {} } },
      { "@ZZ_MEMSET", { R"(;;
;; proc ZZ_MEMSET(...regs) -> void;
;;   reg A  -- value to fill with
;;   reg BC -- amount of bytes, at least 1
;;   reg HL -- ptr to the memory
@ZZ_MEMSET:
  LD (HL), A ; Set the first byte
  DEC BC
  LD A, B
  OR C       ; Check if that was the only one
  RET Z
  LD D, H
  LD E, L
  INC DE
  LDIR       ; Spread it over the rest
  RET
)", {} } },
    };
    return t;
  }
};

};
