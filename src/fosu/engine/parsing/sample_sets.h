#pragma once

#include <fosu/engine/isa.h>
#include <fosu/enums.h>
#include <fosu/types.h>

#include <optional>

namespace fosu::internal {
inline namespace FOSU_ENGINE {

inline std::optional<SampleSet> parse_sample_set(i64 value) {
  if (value < 0 || value > 3)
    return std::nullopt;
  return static_cast<SampleSet>(value);
}

}  // namespace FOSU_ENGINE
}  // namespace fosu::internal
