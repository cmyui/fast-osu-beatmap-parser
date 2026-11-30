#pragma once

// Branchless SWAR digit-run detection and conversion, used for slider
// control points and decimal parsing. Portable (plain integer ops, works
// on ARM too); assumes a little-endian target.
//
// All helpers load 8 bytes at `p` unconditionally, so they inherit the
// parser-wide contract: kBufferPadding readable zero bytes past the end
// of the input buffer.

#include <fosu/engine/isa.h>
#include <fosu/types.h>

#include <cstring>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace fosu::internal {
inline namespace FOSU_ENGINE {

inline u32 load_u32_le(const char* p) {
  u32 v;
  memcpy(&v, p, 4);
  return v;
}

inline u64 load_u64_le(const char* p) {
  u64 v;
  memcpy(&v, p, 8);
  return v;
}

// Nonzero bytes mark the non-digits among the next 8 bytes, exactly up to
// and including the first one. A byte is a digit iff its high nibble is 3 and
// adding 6 doesn't change that (which rules out ':'..'?'). The +6 carry can
// only corrupt classification of bytes *after* a non-digit byte.
inline u64 nondigit_bytes8(const char* p) {
  const u64     chunk = load_u64_le(p);
  constexpr u64 kHi = 0xF0F0F0F0F0F0F0F0ull;
  constexpr u64 kThrees = 0x3030303030303030ull;
  return ((chunk & kHi) ^ kThrees) |
         (((chunk + 0x0606060606060606ull) & kHi) ^ kThrees);
}

// Whether the next `n` (1..8) bytes are all digits.
inline bool leading_digits(const char* p, u32 n) {
  return !(nondigit_bytes8(p) & (~0ull >> (64 - 8 * n)));
}

// Number of leading ASCII digits in the next 8 bytes (0..8).
inline u32 digit_run8(const char* p) {
  const u64 nondigit = nondigit_bytes8(p);
  if (nondigit == 0)
    return 8;
#if defined(_MSC_VER)
  unsigned long index;
  _BitScanForward64(&index, nondigit);
  return index >> 3;
#else
  return static_cast<u32>(__builtin_ctzll(nondigit)) >> 3;
#endif
}

// Convert `len` (1..4) leading digits at `p`. Digits are left-shifted so
// the value gains leading zeros, then two multiply steps combine pairs:
// bytes -> "tens", 16-bit lanes -> full value.
inline u32 swar_parse_u32(const char* p, u32 len) {
  u32 c = load_u32_le(p) & 0x0F0F0F0F;
  c <<= 8 * (4 - len);
  c = (c * 2561u) >> 8;                        //   10*256 + 1
  return ((c & 0x00FF00FF) * 6553601u) >> 16;  // 100*65536 + 1
}

// Convert `len` (1..8) leading digits at `p`.
inline u64 swar_parse_u64(const char* p, u32 len) {
  u64 c = load_u64_le(p) & 0x0F0F0F0F0F0F0F0Full;
  c <<= 8 * (8 - len);
  c = (c * 2561ull) >> 8;
  c = ((c & 0x00FF00FF00FF00FFull) * 6553601ull) >> 16;
  return ((c & 0x0000FFFF0000FFFFull) * 42949672960001ull) >>
         32;  // 1e4*2^32 + 1
}

}  // namespace FOSU_ENGINE
}  // namespace fosu::internal
