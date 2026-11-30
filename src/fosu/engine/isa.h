#pragma once

// The instruction set engine code is compiled for, from the compiler's flags
// (or FOSU_COMPILE_AVX2 and FOSU_DISABLE_SIMD).
#if (defined(FOSU_COMPILE_AVX2) ||                                     \
     (!defined(_MSC_VER) && defined(__AVX2__) && defined(__BMI__))) && \
    !defined(FOSU_DISABLE_SIMD)
#define FOSU_SIMD_X86 1
#include <immintrin.h>
#else
#define FOSU_SIMD_X86 0
#endif
#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(FOSU_DISABLE_SIMD)
#define FOSU_SIMD_NEON 1
#include <arm_neon.h>
#else
#define FOSU_SIMD_NEON 0
#endif
#define FOSU_SIMD (FOSU_SIMD_X86 || FOSU_SIMD_NEON)

// Engine code is compiled once for each instruction set it's built for, in a
// namespace of that set's own, so builds for several can share a binary and
// its caller can pick one at runtime: their inline functions don't merge.
#if FOSU_SIMD_X86
#define FOSU_ENGINE avx2
#elif FOSU_SIMD_NEON
#define FOSU_ENGINE neon
#else
#define FOSU_ENGINE scalar
#endif
