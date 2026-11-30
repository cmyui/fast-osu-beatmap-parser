#pragma once

#include <fosu/beatmap.h>
#include <fosu/beatmap_header.h>
#include <fosu/engine/isa.h>
#include <fosu/engine/parsing/field_values.h>
#include <fosu/engine/parsing/key_value.h>
#include <fosu/engine/parsing/numbers.h>
#include <fosu/engine/parsing/sample_sets.h>
#include <fosu/engine/parsing/string_lookup.h>
#include <fosu/engine/primitives/byte_scan.h>
#include <fosu/enums.h>
#include <fosu/format.h>
#include <fosu/parse_options.h>
#include <fosu/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace fosu::internal {
inline namespace FOSU_ENGINE {

inline std::optional<i32> parse_mode(std::string_view input) {
  const auto value = parse_field_integer(input);
  if (!value || *value < 0 || *value > 3)
    return std::nullopt;
  return value;
}

// Legacy Enum.Parse accepts names, comma-separated combinations, and the full
// int32 range. Individual domains can impose stricter rules on that spelling.
inline std::optional<i32> parse_legacy_enum(std::string_view            input,
                                            const StringLookup<i32, 4>& names) {
  const char* p = skip_numeric_space(input.data(), input.data() + input.size());
  const char* end = input.data() + input.size();
  while (end > p && skip_numeric_space(end - 1, end) == end)
    --end;
  i64         number;
  const char* q = parse_i64(p, end, number);
  if (q != p && q == end && number >= INT32_MIN && number <= INT32_MAX)
    return static_cast<i32>(number);
  i32 value = 0;
  do {
    const auto* comma = find_byte<','>(p, end);
    const char* part_end = comma;
    while (part_end > p &&
           skip_numeric_space(part_end - 1, part_end) == part_end)
      --part_end;
    const auto* named_value =
        names.find({p, static_cast<size_t>(part_end - p)});
    if (!named_value)
      return std::nullopt;
    value |= *named_value;
    if (comma == end)
      return value;
    p = skip_numeric_space(comma + 1, end);
  } while (p < end);
  return std::nullopt;
}

inline std::optional<i32> parse_countdown(std::string_view input) {
  static constexpr auto names = make_string_lookup<i32>({
      {"None", 0},
      {"Normal", 1},
      {"HalfSpeed", 2},
      {"DoubleSpeed", 3},
  });
  return parse_legacy_enum(input, names);
}

inline std::optional<SampleSet> parse_field_sample_set(std::string_view input) {
  static constexpr auto names = make_string_lookup<i32>({
      {"None", 0},
      {"Normal", 1},
      {"Soft", 2},
      {"Drum", 3},
  });
  // Sample sets are choices, not flags.
  if (input.find(',') != std::string_view::npos)
    return std::nullopt;
  const auto value = parse_legacy_enum(input, names);
  return value ? parse_sample_set(*value) : std::nullopt;
}

inline bool parse_skin_sprites(BeatmapHeader& header, std::string_view input) {
  header.use_skin_sprites = !input.empty() && input.front() == '1';
  return true;
}

template <Format F>
bool parse_preview_time(BeatmapHeader& header, std::string_view input) {
  const auto time = parse_field_integer(input);
  if (!time)
    return false;
  const i32 offset = *time != -1 ? F.time_offset : 0;
  header.preview_time = static_cast<i32>(static_cast<u32>(*time) + offset);
  return true;
}

// stable clamps stack leniency to [0, 1]; lazer keeps any value.
template <Client C>
std::optional<f64> parse_stack_leniency(std::string_view input) {
  const auto value = parse_field_float(input);
  if (C == Client::Stable && value)
    return std::clamp(*value, 0.0, 1.0);
  return value;
}

template <Format F, Client C>
inline constexpr auto kGeneralFields = make_string_lookup<FieldParser>({
    {"AudioFilename", assign_field_text<&BeatmapHeader::audio_filename>},
    {"AudioLeadIn",
     assign_field_value<&BeatmapHeader::audio_lead_in, parse_field_integer>},
    {"PreviewTime", parse_preview_time<F>},
    {"CountdownOffset",
     assign_field_value<&BeatmapHeader::countdown_offset, parse_field_integer>},
    {"Countdown",
     assign_field_value<&BeatmapHeader::countdown, parse_countdown>},
    {"SampleSet",
     assign_field_value<&BeatmapHeader::sample_set, parse_field_sample_set>},
    {"SampleVolume",
     assign_field_value<&BeatmapHeader::sample_volume, parse_field_integer>},
    {"SamplesMatchPlaybackRate",
     assign_field_value<&BeatmapHeader::samples_match_playback_rate,
                        parse_field_boolean>},
    {"StackLeniency", assign_field_value<&BeatmapHeader::stack_leniency,
                                         parse_stack_leniency<C>>},
    {"Mode", assign_field_value<&BeatmapHeader::mode, parse_mode>},
    {"LetterboxInBreaks",
     assign_field_value<&BeatmapHeader::letterbox_in_breaks,
                        parse_field_boolean>},
    {"WidescreenStoryboard",
     assign_field_value<&BeatmapHeader::widescreen_storyboard,
                        parse_field_boolean>},
    {"EpilepsyWarning",
     assign_field_value<&BeatmapHeader::epilepsy_warning, parse_field_boolean>},
    {"SpecialStyle",
     assign_field_value<&BeatmapHeader::special_style, parse_field_boolean>},
    {"UseSkinSprites", parse_skin_sprites},
    {"OverlayPosition", assign_field_text<&BeatmapHeader::overlay_position>},
    {"SkinPreference", assign_field_text<&BeatmapHeader::skin_preference>},
});

template <Format F, Client C>
const char* parse_general_section(Beatmap&    beatmap,
                                  const char* p,
                                  const char* end) {
  return parse_key_value_section<C>(beatmap, kGeneralFields<F, C>, p, end);
}

}  // namespace FOSU_ENGINE
}  // namespace fosu::internal
