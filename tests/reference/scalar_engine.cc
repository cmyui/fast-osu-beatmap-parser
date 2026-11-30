#include <fosu/engine/isa.h>
#include <fosu/engine/parse_document.h>
#include <fosu/engine/parsing_engine.h>

static_assert(!FOSU_SIMD);

// Compiled without SIMD, in the same executable as the SIMD engine: its own
// namespace keeps their inline functions apart.
const fosu::ParsingEngine* fosu_test_scalar_engine() {
  return &fosu::internal::compiled_engine;
}
