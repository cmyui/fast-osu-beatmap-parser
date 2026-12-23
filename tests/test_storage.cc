#include <fosu/arena.h>
#include <fosu/beatmap.h>
#include <fosu/engine/parse_document.h>
#include <fosu/engine/parsing_engine.h>
#include <fosu/enums.h>
#include <fosu/mods.h>
#include <fosu/os.h>
#include <fosu/parse_options.h>
#include <fosu/parser.h>
#include <fosu/slider_event.h>
#include <fosu/slider_path.h>
#include <fosu/types.h>
#include <tests/support/equality.h>
#include <tests/support/scalar_engine.h>
#include <tests/support/test.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

static void test_reparse_reuses_arena_memory() {
  auto input = std::string("[HitObjects]\n16,32,100,1,0\n32,64,200,1,0\n");
  fosu::Parser parser;
  const auto&  first = require_parse(parser.parse(input));
  const auto*  allocation = first.hit_objects.data();

  const auto&  second = require_parse(parser.parse(input));
  CHECK_EQ(second.hit_objects.size(), 2u);
  CHECK(second.hit_objects.data() == allocation);
  fosu::Parser expected;
  CHECK_EQ(canonical(second), canonical(require_parse(expected.parse(input))));
}

static void test_reparse_accepts_larger_arrays() {
  auto        initial = std::string("[HitObjects]\n24,48,500,1,0\n");
  std::string text = "[HitObjects]\n";
  for (size_t i = 0; i < 5000; ++i)
    text += "72,144,600,1,4\n";
  auto         replacement = std::string(text);

  fosu::Parser parser;
  require_parse(parser.parse(initial));
  const auto& beatmap = require_parse(parser.parse(replacement));
  CHECK_EQ(beatmap.hit_objects.size(), 5000u);
  fosu::Parser expected;
  CHECK_EQ(canonical(beatmap),
           canonical(require_parse(expected.parse(replacement))));
}

static void test_reparse_clears_omitted_sections() {
  auto initial = std::string(
      "osu file format v14\n"
      "[General]\nAudioFilename:previous.mp3\nSampleSet:Soft\n"
      "[Editor]\nGridSize:16\n"
      "[Metadata]\nTitle:Previous title\nBeatmapID:123\n"
      "[Difficulty]\nOverallDifficulty:9\nApproachRate:10\n"
      "[Events]\n0,0,\"previous.jpg\",0,0\n2,50,100\n"
      "[TimingPoints]\n0,500\n"
      "[Colours]\nCombo1:0,128,255\n"
      "[HitObjects]\n64,96,700,2,0,B|128:192|192:96,1,200\n");
  auto replacement =
      std::string("osu file format v14\n[Metadata]\nTitle:Replacement title\n");
  fosu::Parser parser;
  const auto&  initial_map = require_parse(parser.parse(initial));
  CHECK(!initial_map.sliders.empty() && !initial_map.timing_points.empty());

  const auto& beatmap = require_parse(parser.parse(replacement));
  CHECK(beatmap.title == "Replacement title");
  CHECK_EQ(beatmap.beatmap_id, 0);
  CHECK(beatmap.audio_filename.empty() && beatmap.background.empty());
  CHECK(beatmap.sample_set == fosu::SampleSet::Normal);
  CHECK_EQ(beatmap.grid_size, 0);
  CHECK_EQ(beatmap.od, 5);
  CHECK_EQ(beatmap.ar, 5);
  CHECK(beatmap.breaks.empty() && beatmap.combo_colours.empty());
  CHECK(beatmap.timing_points.empty() && beatmap.hit_objects.empty());
  CHECK(beatmap.sliders.empty() && beatmap.slider_points.empty());
  fosu::Parser expected;
  CHECK_EQ(canonical(beatmap),
           canonical(require_parse(expected.parse(replacement))));
}

static void test_empty_reparse_resets_defaults() {
  auto initial = std::string(
      "[General]\nStackLeniency:0.2\nSampleSet:Drum\n"
      "[Metadata]\nTitle:Before empty input\n"
      "[HitObjects]\ninvalid\n96,192,800,1,0\n");
  auto         empty = std::string("");
  fosu::Parser parser;
  const auto&  initial_map = require_parse(parser.parse(initial, kLazer));
  CHECK_EQ(initial_map.stats.malformed_lines, 1u);

  const auto& beatmap = require_parse(parser.parse(empty));
  CHECK(beatmap.title.empty() && beatmap.hit_objects.empty());
  CHECK_EQ(beatmap.stats.malformed_lines, 0u);
  CHECK_EQ(beatmap.stats.fast_path_lines, 0u);
  CHECK_EQ(beatmap.stats.slow_path_lines, 0u);
  CHECK_EQ(beatmap.stack_leniency, double(0.7f));
  CHECK(beatmap.sample_set == fosu::SampleSet::Normal);
  fosu::Parser expected;
  CHECK_EQ(canonical(beatmap), canonical(require_parse(expected.parse(empty))));
}

static void test_large_arena_arrays() {
  std::string circles = "osu file format v14\n[HitObjects]\n";
  std::string sliders = "osu file format v14\n[HitObjects]\n";
  std::string timing = "osu file format v14\n[TimingPoints]\n";
  for (fosu::i32 i = 0; i < 3000; ++i) {
    if (i == 1500) {
      circles += "[HitObjects]\n";
      sliders += "[HitObjects]\n";
      timing += "[TimingPoints]\n";
    }
    circles += "1,2,3,1,0\n";
    if (i == 0 || i == 1500) {
      sliders += "1,2,3,2,0,B|1:2|bad,1,10\n";
      sliders += "1,2,3,2,0,B|7:8|9:10,9001,10\n";
    }
    sliders += "1,2,3,2,0,B|1:2|3:4|5:6,1,10\n";
    timing += "0,500\n";
  }
  auto circle_input = std::string(circles);
  auto slider_input = std::string(sliders);
  auto timing_input = std::string(timing);

  for (bool simd : {false, true}) {
    fosu::Parser parser(simd ? fosu::internal::compiled_engine
                             : fosu_test::scalar_engine());
    const auto&  circles_map = require_parse(parser.parse(circle_input));
    CHECK_EQ(circles_map.hit_objects.size(), 3000u);
    CHECK(circles_map.sliders.empty() && circles_map.slider_points.empty());
    CHECK_EQ(circles_map.hit_objects.back().slider, fosu::HitObject::kNoSlider);
    CHECK(circles_map.hit_objects.back().hit_sample.empty());

    const auto& sliders_map = require_parse(parser.parse(slider_input, kLazer));
    CHECK_EQ(sliders_map.hit_objects.size(), 3000u);
    CHECK_EQ(sliders_map.sliders.size(), 3000u);
    CHECK_EQ(sliders_map.slider_points.size(), 9000u);
    CHECK_EQ(sliders_map.stats.malformed_lines, 4u);
    for (size_t i = 0; i < 3000; ++i) {
      const auto& slider = sliders_map.sliders[i];
      CHECK_EQ(sliders_map.hit_objects[i].slider, i);
      CHECK_EQ(slider.point_begin, 3 * i);
      CHECK_EQ(slider.point_count, 3u);
      CHECK_EQ(sliders_map.slider_points[slider.point_begin].x, 1);
      CHECK_EQ(sliders_map.slider_points[slider.point_begin + 2].y, 6);
    }

    const auto& timing_map = require_parse(parser.parse(timing_input));
    CHECK_EQ(timing_map.timing_points.size(), 3000u);
    CHECK_EQ(timing_map.timing_points.back().beat_length, 500);
    CHECK(timing_map.hit_objects.empty());
  }
}

static void test_rejected_slider_points() {
  const char* cases[] = {
      "B|7:8|bad,1,10",      "B|7:8|9:10",           "B|7:8|9:10,bad,10",
      "B|7:8|9:10,1,131073", "B|7:8|9:10,1,10,,/:0", "B|7:8|9:10,1,10,,,/:0",
  };
  for (const char* tail : cases) {
    auto input = std::string(std::string("[HitObjects]\n1,2,3,2,0,") + tail +
                             "\n1,2,4,2,0,L|11:12,1,10\n");
    for (bool simd : {false, true}) {
      fosu::Parser parser(simd ? fosu::internal::compiled_engine
                               : fosu_test::scalar_engine());
      const auto&  beatmap = require_parse(parser.parse(input, kLazer));
      CHECK_EQ(beatmap.stats.malformed_lines, 1u);
      CHECK_EQ(beatmap.hit_objects.size(), 1u);
      CHECK_EQ(beatmap.sliders.size(), 1u);
      CHECK_EQ(beatmap.slider_points.size(), 1u);
      CHECK_EQ(beatmap.sliders[0].point_begin, 0u);
      CHECK_EQ(beatmap.slider_points[0].x, 11);
    }
  }
  for (bool simd : {false, true}) {
    const auto map = parse_str(
        "osu file format v128\n[HitObjects]\n"
        "1,2,3,2,0,B|7:8|L|9:10,1,bad\n"
        "1,2,4,2,0,L|11:12,1,10\n",
        simd, kLazer);
    CHECK_EQ(map.stats.malformed_lines, 1u);
    CHECK_EQ(map.hit_objects.size(), 1u);
    CHECK_EQ(map.sliders.size(), 1u);
    CHECK_EQ(map.slider_points.size(), 1u);
    CHECK(map.slider_segments.empty());
  }
}

static void test_canonical_dump_covers_parsed_values() {
  fosu::Parser parser;
  auto         parsed = parser.parse(
      "osu file format v128\n[Editor]\nVelocityPresets:1,2\n"
      "[TimingPoints]\n0,500\n[HitObjects]\n"
      "10.25,20.25,1000,2,0,B2|100.25:0|100:100|0:100,1,300\n",
      {.calculate_slider_paths = true,
       .calculate_slider_events = true,
       .apply_stacking = true,
       .client = fosu::Client::Lazer});
  auto& map = require_parse(parsed);
  CHECK_EQ(map.slider_segments.size(), 1u);
  CHECK_EQ(map.slider_paths.size(), 1u);
  CHECK_EQ(map.slider_events.size(), 1u);
  CHECK_EQ(map.stacking.size(), 1u);
  const std::string original = canonical(map);
  const auto        detects = [&](auto& field, auto replacement) {
    const auto saved = field;
    field = replacement;
    CHECK(canonical(map) != original);
    field = saved;
  };
  detects(map.hit_objects[0].x, 10.75f);
  detects(map.slider_points[0].x, 100.75f);
  detects(map.slider_segments[0].degree, std::optional<fosu::u32>{3});
  detects(map.velocity_presets[0], 4.0);
  detects(map.slider_paths[0].points.back().y, 42.0f);
  detects(map.slider_events[0][0].time, 999.0);
  detects(map.stacking[0].stack_height, 42);
}

static void test_option_combinations_on_reused_parser() {
  const std::string input =
      "osu file format v14\n[General]\nMode:0\n[Difficulty]\n"
      "SliderMultiplier:1\nSliderTickRate:1\n[TimingPoints]\n0,500\n"
      "[HitObjects]\n100,100,1000,1,0\n100,100,1100,2,0,"
      "L|200:100,2,100\n";
  const fosu::Mods mods = fosu::Mods::HardRock | fosu::Mods::DoubleTime;
  for (const auto* engine :
       {&fosu::internal::compiled_engine, &fosu_test::scalar_engine()}) {
    fosu::Parser             parser(*engine);
    fosu::Parser             fresh(*engine);
    const fosu::ParseOptions full{
        .calculate_slider_events = true, .apply_stacking = true, .mods = mods};
    const auto& with_events = require_parse(parser.parse(input, full));
    CHECK(with_events.slider_paths.empty());
    CHECK_EQ(with_events.slider_events.size(), 1u);
    CHECK_EQ(with_events.stacking.size(), 2u);
    CHECK_EQ(canonical(with_events),
             canonical(require_parse(fresh.parse(input, full))));
    const double end_time = with_events.hit_objects[1].end_time;
    const auto&  duration = require_parse(parser.parse(
        input, {.calculate_slider_end_times = true, .mods = mods}));
    CHECK_EQ(duration.hit_objects[1].end_time, end_time);
    CHECK(duration.slider_paths.empty() && duration.slider_events.empty());
    CHECK(duration.stacking.empty());
    CHECK_EQ(canonical(duration),
             canonical(require_parse(fresh.parse(
                 input, {.calculate_slider_end_times = true, .mods = mods}))));
    const auto& partial =
        require_parse(parser.parse(input, {.sections = fosu::kSectionHitObjects,
                                           .calculate_slider_events = true,
                                           .apply_stacking = true}));
    CHECK(partial.timing_points.empty());
    CHECK(partial.slider_paths.empty());
    CHECK_EQ(partial.slider_events.size(), 1u);
    CHECK_EQ(partial.stacking.size(), 2u);
    CHECK_EQ(canonical(partial),
             canonical(require_parse(
                 fresh.parse(input, {.sections = fosu::kSectionHitObjects,
                                     .calculate_slider_events = true,
                                     .apply_stacking = true}))));
    const auto& raw = require_parse(parser.parse(input));
    CHECK(raw.slider_paths.empty() && raw.slider_events.empty());
    CHECK(raw.stacking.empty());
    CHECK_EQ(raw.hit_objects[1].end_time, 0);
    CHECK_EQ(canonical(raw), canonical(require_parse(fresh.parse(input))));
  }
}

// A path can have millions of points, so events and stacking don't give them.
static void test_paths_are_only_given_when_requested() {
  const std::string input =
      "osu file format v14\n[Difficulty]\nSliderMultiplier:1\n"
      "[TimingPoints]\n0,500\n[HitObjects]\n"
      "100,100,1000,2,0,P|150:150|200:100,2,150\n100,100,2600,1,0\n";
  for (const auto client : {fosu::Client::Stable, fosu::Client::Lazer}) {
    for (const auto* engine :
         {&fosu::internal::compiled_engine, &fosu_test::scalar_engine()}) {
      fosu::Parser       without_paths(*engine);
      fosu::Parser       with_paths(*engine);
      fosu::ParseOptions options{.calculate_slider_events = true,
                                 .apply_stacking = true,
                                 .client = client};
      const auto& map = require_parse(without_paths.parse(input, options));
      options.calculate_slider_paths = true;
      auto& full = require_parse(with_paths.parse(input, options));
      CHECK(map.slider_paths.empty());
      CHECK_EQ(full.slider_paths.size(), 1u);
      full.slider_paths = {};
      CHECK_EQ(canonical(map), canonical(full));
    }
  }
}

static void test_event_budget_failure_and_reuse() {
  const std::string oversized =
      "[Difficulty]\nSliderMultiplier:1\nSliderTickRate:8\n"
      "[TimingPoints]\n0,500\n[HitObjects]\n"
      "0,0,1000,2,0,L|100000:0,9000,100000\n";
  const std::string small =
      "[TimingPoints]\n0,500\n[HitObjects]\n"
      "0,0,1000,2,0,L|100:0,1,100\n";
  for (const auto* engine :
       {&fosu::internal::compiled_engine, &fosu_test::scalar_engine()}) {
    fosu::Parser parser(*engine);
    const auto   failed =
        parser.parse(oversized, {.calculate_slider_events = true});
    CHECK(!failed);
    const auto& recovered =
        require_parse(parser.parse(small, {.calculate_slider_events = true}));
    CHECK_EQ(recovered.slider_events.size(), 1u);
    CHECK_EQ(recovered.hit_objects.size(), 1u);
  }
}

static void test_tick_endpoint_exclusion() {
  for (const auto* engine :
       {&fosu::internal::compiled_engine, &fosu_test::scalar_engine()}) {
    fosu::Parser parser(*engine);
    for (const auto [length, tick_count] :
         {std::pair{14.49, 0u}, std::pair{14.5, 0u}, std::pair{14.51, 1u}}) {
      const std::string input =
          "osu file format v14\n[Difficulty]\nSliderMultiplier:1\n"
          "SliderTickRate:8\n"
          "[TimingPoints]\n0,500\n[HitObjects]\n"
          "0,0,1000,2,0,L|100:0,1," +
          std::to_string(length) + "\n";
      const auto& map =
          require_parse(parser.parse(input, {.calculate_slider_events = true}));
      CHECK_EQ(map.slider_events.size(), 1u);
      size_t ticks = 0;
      for (const auto& event : map.slider_events[0])
        ticks += event.type == fosu::SliderEventType::Tick;
      CHECK_EQ(ticks, tick_count);
    }
  }
}

static void test_multisegment_path_trim() {
  const std::string input =
      "osu file format v128\n[HitObjects]\n"
      "0,0,1000,2,0,L|100:0|L|100:100,1,50\n";
  for (const auto* engine :
       {&fosu::internal::compiled_engine, &fosu_test::scalar_engine()}) {
    fosu::Parser parser(*engine);
    const auto&  map =
        require_parse(parser.parse(input, {.calculate_slider_paths = true,
                                           .client = fosu::Client::Lazer}));
    CHECK_EQ(map.slider_segments.size(), 2u);
    CHECK_EQ(map.slider_paths.size(), 1u);
    CHECK_EQ(map.slider_paths[0].distance(), 50);
    const auto end = fosu::slider_position_at(map.slider_paths[0], 1);
    CHECK_EQ(end.x, 50);
    CHECK_EQ(end.y, 0);
  }
}

static void test_failed_parse_resets_and_parser_remains_reusable() {
  fosu::Parser parser;
  auto         input =
      std::string("osu file format v14\n[Metadata]\nTitle:Before failure\n");
  CHECK(parser.parse(input));

  auto failed = parser.parse(input, {.sections = 1});
  CHECK(!failed);
  CHECK(parser.error().code == fosu::ParseErrorCode::InvalidOptions);

  const auto& recovered = require_parse(parser.parse(input));
  CHECK(recovered.title == "Before failure");
  CHECK(parser.error().code == fosu::ParseErrorCode::None);
}

static void test_arena_interface() {
  fosu::Arena* arena = fosu::arena_alloc(256u << 10);
  CHECK(arena != nullptr);
  const size_t initial = fosu::arena_pos(arena);
  auto*        first = fosu::arena_push_array<uint32_t>(arena, 16);
  CHECK(first != nullptr);
  CHECK(reinterpret_cast<uintptr_t>(first) % alignof(uint32_t) == 0);
  const size_t checkpoint = fosu::arena_pos(arena);
  {
    const fosu::TempArena temp{arena};
    // Commits beyond the first step; the reservation still bounds pushes.
    CHECK(fosu::arena_push(arena, 96u << 10, alignof(uint64_t)) != nullptr);
    CHECK(fosu::arena_push(arena, 256u << 10, 1) == nullptr);
  }
  CHECK_EQ(fosu::arena_pos(arena), checkpoint);
  fosu::arena_clear(arena);
  CHECK_EQ(fosu::arena_pos(arena), initial);
  fosu::arena_release(arena);
}

static void test_input_size_overflow() {
  char         byte = 0;
  fosu::Parser parser;
  auto         memory_result =
      parser.parse({&byte, std::numeric_limits<size_t>::max()});
  CHECK(!memory_result);
}

static void test_parser_prepares_engine_input_and_output() {
  static fosu::i32          calls = 0;
  const fosu::ParsingEngine engine{
      fosu::EngineKind::Scalar,
      [](std::span<const char> input, fosu::Beatmap& beatmap,
         fosu::ParseOptions options) noexcept -> fosu::ParseError {
        ++calls;
        CHECK_EQ(options.sections, fosu::kSectionHitObjects);
        CHECK_EQ(std::string_view(input.data(), input.size()), "1,2,3,1,0");
        for (size_t i = 0; i < fosu::kBufferPadding; ++i)
          CHECK_EQ(input.data()[input.size() + i], '\0');
        CHECK(!beatmap.hit_objects.empty());
        CHECK_EQ(beatmap.sample_set, fosu::SampleSet::Normal);
        // Like a real engine, trim every array to what was parsed.
        const auto objects = beatmap.hit_objects.first(1);
        beatmap = {};
        beatmap.hit_objects = objects;
        beatmap.hit_objects[0] = {};
        beatmap.hit_objects[0].x = 42;
        return {};
      },
  };
  fosu::Parser parser(engine);
  std::string  input = "1,2,3,1,0";
  const auto&  beatmap = require_parse(
      parser.parse(input, {.sections = fosu::kSectionHitObjects}));
  CHECK_EQ(beatmap.hit_objects.size(), 1u);
  CHECK_EQ(beatmap.hit_objects[0].x, 42);
  CHECK(!parser.parse(input, {.sections = 1}));
  CHECK_EQ(calls, 1);
}

int main() {
  test_parser_prepares_engine_input_and_output();
  test_reparse_reuses_arena_memory();
  test_reparse_accepts_larger_arrays();
  test_reparse_clears_omitted_sections();
  test_empty_reparse_resets_defaults();
  test_large_arena_arrays();
  test_rejected_slider_points();
  test_canonical_dump_covers_parsed_values();
  test_option_combinations_on_reused_parser();
  test_paths_are_only_given_when_requested();
  test_event_budget_failure_and_reuse();
  test_tick_endpoint_exclusion();
  test_multisegment_path_trim();
  test_failed_parse_resets_and_parser_remains_reusable();
  test_arena_interface();
  test_input_size_overflow();
  return test_result();
}
