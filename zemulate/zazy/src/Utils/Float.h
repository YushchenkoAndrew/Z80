#pragma once
#include <cmath>
#include <cstdint>

namespace Zazy {
namespace Float {

/**
 * The two float formats of lib/MATH.z80, as compile time conversions (constants, folding, global data).
 *
 *   float_24t  A = s eeeeeee (bias 63), HL = 16 bit fraction, hidden 1.  e = 0: zero, e = 127: inf (f = 0) / NaN.
 *              Packed as (A << 16) | HL.  Results below 2^-62 flush to zero.
 *   float_16t  IEEE binary16 (bias 15, 10 bit fraction); subnormals flush to zero.
 *
 * Rounding is to nearest, ties away from zero, like the routines do at run time.
 */
constexpr uint32_t F24_NAN = 0x7F8000;

inline uint32_t toF24(double v) {
  if (std::isnan(v)) return F24_NAN;
  uint32_t s = std::signbit(v) ? 0x80 : 0;
  v = std::fabs(v);
  if (std::isinf(v)) return (s | 0x7F) << 16;
  if (v == 0) return 0;
  int ex;
  double m = std::frexp(v, &ex);                       // v = m * 2^ex, m in [0.5, 1)
  int e = ex - 1 + 63;
  double f = std::round((2 * m - 1) * 65536.0);
  if (f >= 65536.0) { f = 0; e++; }
  if (e <= 0) return 0;
  if (e >= 127) return (s | 0x7F) << 16;
  return ((s | (uint32_t)e) << 16) | (uint32_t)f;
}

inline double fromF24(uint32_t b) {
  uint32_t a = (b >> 16) & 0xFF, f = b & 0xFFFF, e = a & 0x7F;
  double sg = (a & 0x80) ? -1.0 : 1.0;
  if (e == 0) return 0.0;
  if (e == 127) return f == 0 ? sg * INFINITY : NAN;
  return sg * std::ldexp(1.0 + f / 65536.0, (int)e - 63);
}

inline uint16_t toF16(double v) {
  if (std::isnan(v)) return 0x7E00;
  uint16_t s = std::signbit(v) ? 0x8000 : 0;
  v = std::fabs(v);
  if (std::isinf(v)) return s | 0x7C00;
  if (v == 0) return 0;
  int ex;
  double m = std::frexp(v, &ex);
  int e = ex - 1 + 15;
  double f = std::round((2 * m - 1) * 1024.0);
  if (f >= 1024.0) { f = 0; e++; }
  if (e <= 0) return 0;
  if (e >= 31) return s | 0x7C00;
  return s | (uint16_t)(e << 10) | (uint16_t)f;
}

inline double fromF16(uint16_t b) {
  int e = (b >> 10) & 31, f = b & 1023;
  double sg = (b & 0x8000) ? -1.0 : 1.0;
  if (e == 0) return 0.0;
  if (e == 31) return f == 0 ? sg * INFINITY : NAN;
  return sg * std::ldexp(1.0 + f / 1024.0, e - 15);
}

inline double roundTo24(double v) { return fromF24(toF24(v)); }
inline double roundTo16(double v) { return fromF16(toF16(v)); }

}
}
