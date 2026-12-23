#pragma once

// Copyright (c) ppy Pty Ltd <contact@ppy.sh>.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#include <fosu/arena.h>
#include <fosu/beatmap.h>
#include <fosu/compiler.h>
#include <fosu/enums.h>
#include <fosu/format.h>
#include <fosu/parse_options.h>
#include <fosu/slider_path.h>
#include <fosu/types.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <numbers>
#include <optional>
#include <span>

namespace fosu::internal {

// Match the official decoder's separate single-precision operations.
FOSU_FP_CONTRACT_OFF_BEGIN

// osu! computes curve geometry in single precision, relative to the slider
// head.
using CurvePoint = PathPoint;

// Whether the map's sliders are osu!lazer's osu!standard ones: its Slider
// recomputes the decoded slider's velocity, span duration and repeat times,
// and simplifies Catmull paths. Other modes keep the decoder's values.
inline bool uses_lazer_standard_sliders(const Beatmap& map, Client client) {
  return client == Client::Lazer && map.mode == 0;
}

// Duration only needs the distance and final edge, not a retained path array.
struct CurveDistance {
  f64        length = 0;
  CurvePoint last{}, previous{};
  size_t     count = 0;
  bool       first_in_segment = false;

  void begin_segment() { first_in_segment = true; }

  void append(CurvePoint point) {
    if (first_in_segment && count && last == point) {
      first_in_segment = false;
      return;
    }
    first_in_segment = false;
    if (count)
      length += (point - last).length();
    previous = last;
    last = point;
    ++count;
  }
};

inline void subdivide_bezier(std::span<const CurvePoint> points,
                             CurvePoint*                 left,
                             CurvePoint*                 right,
                             CurvePoint*                 midpoints) {
  const size_t count = points.size();
  std::copy(points.begin(), points.end(), midpoints);
  for (size_t i = 0; i < count; ++i) {
    left[i] = midpoints[0];
    right[count - i - 1] = midpoints[count - i - 1];
    for (size_t j = 0; j < count - i - 1; ++j)
      midpoints[j] = (midpoints[j] + midpoints[j + 1]) * 0.5f;
  }
}

inline bool flat_enough(CurvePoint a, CurvePoint b, CurvePoint c) {
  return !((a - b * 2 + c).squared_length() > 0.25f);
}

template <typename Curve>
inline bool bezier_distance(std::span<const CurvePoint> points,
                            Curve&                      distance,
                            Arena*                      arena);

template <typename Curve>
inline bool bspline_distance(std::span<const CurvePoint> points,
                             u32                         requested_degree,
                             Curve&                      distance,
                             Arena*                      arena) {
  if (points.size() < 2) {
    for (auto point : points)
      distance.append(point);
    return true;
  }
  const size_t point_count = points.size() - 1;
  const size_t degree = std::min<size_t>(requested_degree, point_count);
  if (!degree)
    return false;
  if (degree == point_count)
    return bezier_distance(points, distance, arena);

  auto* work = arena_push_array<CurvePoint>(arena, points.size());
  auto* bezier = arena_push_array<CurvePoint>(arena, degree + 1);
  if (!work || !bezier)
    return false;
  std::copy(points.begin(), points.end(), work);
  for (size_t i = 0; i < point_count - degree; ++i) {
    bezier[0] = work[i];
    for (size_t j = 0; j < degree - 1; ++j) {
      bezier[j + 1] = work[i + 1];
      for (size_t k = 1; k < degree - j; ++k) {
        const size_t weight = std::min(k, point_count - degree - i);
        work[i + k] =
            (work[i + k] * static_cast<f32>(weight) + work[i + k + 1]) /
            static_cast<f32>(weight + 1);
      }
    }
    bezier[degree] = work[i + 1];
    distance.begin_segment();
    if (!bezier_distance({bezier, degree + 1}, distance, arena))
      return false;
  }
  distance.begin_segment();
  return bezier_distance({work + point_count - degree, degree + 1}, distance,
                         arena);
}

// Quadratic and cubic segments, most of a slider's Bézier pieces, run the
// same subdivision with their points in registers and the pending right
// halves on the stack.
template <typename Curve>
inline bool quadratic_bezier_distance(const CurvePoint* points,
                                      Curve&            distance) {
  struct Quadratic {
    CurvePoint p0, p1, p2;
  };
  Quadratic pending[64];
  size_t    depth = 0;
  Quadratic w{points[0], points[1], points[2]};
  for (;;) {
    const auto a = (w.p0 + w.p1) * 0.5f, b = (w.p1 + w.p2) * 0.5f;
    const auto c = (a + b) * 0.5f;
    if (flat_enough(w.p0, w.p1, w.p2)) {
      distance.append(w.p0);
      distance.append((a + c * 2 + b) * 0.25f);
      if (!depth)
        break;
      w = pending[--depth];
    } else {
      if (depth == std::size(pending))
        return false;
      pending[depth++] = {c, b, w.p2};
      w = {w.p0, a, c};
    }
  }
  distance.append(points[2]);
  return true;
}

template <typename Curve>
inline bool cubic_bezier_distance(const CurvePoint* points, Curve& distance) {
  struct Cubic {
    CurvePoint p0, p1, p2, p3;
  };
  Cubic  pending[64];
  size_t depth = 0;
  Cubic  w{points[0], points[1], points[2], points[3]};
  for (;;) {
    const auto a = (w.p0 + w.p1) * 0.5f, b = (w.p1 + w.p2) * 0.5f,
               c = (w.p2 + w.p3) * 0.5f;
    const auto d = (a + b) * 0.5f, e = (b + c) * 0.5f;
    const auto f = (d + e) * 0.5f;
    if (flat_enough(w.p0, w.p1, w.p2) && flat_enough(w.p1, w.p2, w.p3)) {
      distance.append(w.p0);
      distance.append((a + d * 2 + f) * 0.25f);
      distance.append((f + e * 2 + c) * 0.25f);
      if (!depth)
        break;
      w = pending[--depth];
    } else {
      if (depth == std::size(pending))
        return false;
      pending[depth++] = {f, e, c, w.p3};
      w = {w.p0, a, d, f};
    }
  }
  distance.append(points[3]);
  return true;
}

template <typename Curve>
inline bool bezier_distance(std::span<const CurvePoint> points,
                            Curve&                      distance,
                            Arena*                      arena) {
  const size_t count = points.size();
  if (count == 3)
    return quadratic_bezier_distance(points.data(), distance);
  if (count == 4)
    return cubic_bezier_distance(points.data(), distance);
  auto* work = arena_push_array<CurvePoint>(arena, count * 4);
  if (!work)
    return false;
  auto* left = work + count;
  auto* right = left + count;
  auto* midpoints = right + count;
  std::copy(points.begin(), points.end(), work);

  // Depth-first subdivision, with reusable arena buffers for pending right
  // halves. f32 coordinates converge long before 64 subdivisions.
  CurvePoint* pending[64]{};
  size_t      depth = 0;
  for (;;) {
    bool flat = true;
    for (size_t i = 1; i + 1 < count; ++i) {
      if (!flat_enough(work[i - 1], work[i], work[i + 1])) {
        flat = false;
        break;
      }
    }
    subdivide_bezier({work, count}, left, right, midpoints);
    if (flat) {
      distance.append(work[0]);
      for (size_t i = 1; i + 1 < count; ++i) {
        const auto at = [&](size_t index) {
          return index < count ? left[index] : right[index - count + 1];
        };
        distance.append((at(2 * i - 1) + at(2 * i) * 2 + at(2 * i + 1)) *
                        0.25f);
      }
      if (!depth)
        break;
      std::copy_n(pending[--depth], count, work);
    } else {
      if (depth == std::size(pending))
        return false;
      if (!pending[depth])
        pending[depth] = arena_push_array<CurvePoint>(arena, count);
      if (!pending[depth])
        return false;
      std::copy_n(right, count, pending[depth++]);
      std::copy_n(left, count, work);
    }
  }
  distance.append(points.back());
  return true;
}

inline CurvePoint catmull_point(CurvePoint a,
                                CurvePoint b,
                                CurvePoint c,
                                CurvePoint d,
                                f32        t) {
  const f32 t2 = t * t, t3 = t * t2;
  return (b * 2 + (c - a) * t + (a * 2 - b * 5 + c * 4 - d) * t2 +
          (b * 3 - a - c * 3 + d) * t3) *
         0.5f;
}

// osu!standard's simplification of a Catmull segment's vertices. After each
// vertex it passes on to `curve`, it passes on the next, then skips vertices
// until one is more than 6 px from that one or ends a span or the segment.
// The length of each skipped run, less its chord, adds to `optimised_length`,
// which osu! counts at the start of the path's length.
template <typename Curve>
struct CatmullOptimiser {
  Curve&     curve;
  f64&       optimised_length;
  size_t     count;  // the segment's vertices
  size_t     index = 0;
  CurvePoint start{}, previous{};
  bool       started = false;
  f64        removed = 0;

  void append(CurvePoint point) {
    const size_t i = index++;
    if (!started) {
      curve.append(point);
      start = previous = point;
      started = true;
      return;
    }
    const f32 from_start = (point - start).length();
    removed += (point - previous).length();
    previous = point;
    if (from_start > 6 || (i + 1) % 100 == 0 || i == count - 1) {
      curve.append(point);
      optimised_length += removed - from_start;
      started = false;
      removed = 0;
    }
  }
};

template <typename Curve>
inline void catmull_distance(std::span<const CurvePoint> points,
                             Curve&                      distance) {
  for (size_t i = 0; i + 1 < points.size(); ++i) {
    const auto a = points[i ? i - 1 : i], b = points[i], c = points[i + 1];
    const auto d = i + 2 < points.size() ? points[i + 2] : c * 2 - b;
    for (i32 sample = 0; sample < 100; ++sample) {
      // Match osu!'s paired samples: 0, 1/50, 1/50, 2/50, ... , 1.
      // NOLINTNEXTLINE(bugprone-integer-division)
      const f32 t = static_cast<f32>((sample + 1) / 2) / 50;
      distance.append(catmull_point(a, b, c, d, t));
    }
  }
}

template <typename Curve>
inline bool circular_arc_distance(std::span<const CurvePoint> points,
                                  Curve&                      distance) {
  const auto a = points[0], b = points[1], c = points[2];
  // Like osu!'s PathApproximator, leave a (nearly) degenerate triangle to the
  // Bezier fallback; exactly collinear points have no circle at all.
  const f32  cross = (b.y - a.y) * (c.x - a.x) - (b.x - a.x) * (c.y - a.y);
  if (std::abs(cross) <= 1e-3f)
    return false;
  const f32 divisor = 2 * (a.x * (b - c).y + b.x * (c - a).y + c.x * (a - b).y);
  const auto centre =
      CurvePoint{
          a.squared_length() * (b - c).y + b.squared_length() * (c - a).y +
              c.squared_length() * (a - b).y,
          a.squared_length() * (c - b).x + b.squared_length() * (a - c).x +
              c.squared_length() * (b - a).x} /
      divisor;
  const auto    first = a - centre, last = c - centre;
  const f32     radius = first.length();
  const f64     start = std::atan2(static_cast<f64>(first.y), first.x);
  f64           end = std::atan2(static_cast<f64>(last.y), last.x);
  constexpr f64 circle = 2 * std::numbers::pi;
  while (end < start)
    end += circle;
  f64 range = end - start, direction = 1;
  if ((c - a).y * (b - a).x - (c - a).x * (b - a).y < 0) {
    direction = -1;
    range = circle - range;
  }
  const f64 amount =
      2 * radius <= 0.1f
          ? 2
          : std::max(2.0, std::ceil(range / (2 * std::acos(static_cast<f64>(
                                                     1 - 0.1f / radius)))));
  if (!std::isfinite(amount) || amount >= 1000)
    return false;
  const i32 count = static_cast<i32>(amount);
  const f64 step = direction * range / (amount - 1);
  const f64 step_cos = std::cos(step), step_sin = std::sin(step);
  f64       unit_x = 0, unit_y = 0;
  for (i32 i = 0; i < count; ++i) {
    // Re-anchor every 16 vertices to limit roundoff. Evaluate both endpoints
    // from their absolute angles rather than the recurrence.
    if (i % 16 == 0 || i + 1 == count) {
      const f64 theta = start + direction * (i / (amount - 1)) * range;
      unit_x = std::cos(theta);
      unit_y = std::sin(theta);
    } else {
      const f64 x = unit_x * step_cos - unit_y * step_sin;
      unit_y = unit_y * step_cos + unit_x * step_sin;
      unit_x = x;
    }
    distance.append(centre + CurvePoint{static_cast<f32>(unit_x),
                                        static_cast<f32>(unit_y)} *
                                 radius);
  }
  return true;
}

// With `optimised_length`, Catmull segments are simplified as osu!standard
// does (see CatmullOptimiser).
template <typename Curve>
inline bool approximate_curve_segment(std::span<const CurvePoint> points,
                                      CurveType                   type,
                                      std::optional<u32>          degree,
                                      Curve&                      segment,
                                      Arena*                      arena,
                                      f64* optimised_length = nullptr) {
  if (points.size() == 1 || type == CurveType::Linear ||
      (points.size() == 2 && type != CurveType::Catmull)) {
    for (auto point : points)
      segment.append(point);
  } else if (type == CurveType::Catmull && optimised_length) {
    CatmullOptimiser<Curve> optimiser{segment, *optimised_length,
                                      100 * (points.size() - 1)};
    catmull_distance(points, optimiser);
  } else if (type == CurveType::Catmull) {
    catmull_distance(points, segment);
  } else if (type != CurveType::PerfectCurve || points.size() != 3 ||
             !circular_arc_distance(points, segment)) {
    const u32 spline_degree = degree.value_or(points.size() - 1);
    if (!bspline_distance(points, spline_degree, segment, arena))
      return false;
  }
  return true;
}

inline bool curve_segment_distance(std::span<const CurvePoint> points,
                                   CurveType                   type,
                                   CurveDistance&              distance,
                                   Arena*                      arena) {
  CurveDistance segment{.length = distance.length};
  if (!approximate_curve_segment(points, type, std::nullopt, segment, arena))
    return false;
  // Adjacent segments share their first vertex. The last edge is unchanged
  // unless the new segment consists solely of that shared vertex.
  if (segment.count > 1 || !distance.count) {
    distance.previous = segment.previous;
    distance.last = segment.last;
    distance.count += segment.count;
  }
  distance.length = segment.length;
  return true;
}

inline CurveType legacy_curve_type(std::span<const CurvePoint> points,
                                   CurveType                   type) {
  if (type != CurveType::PerfectCurve)
    return type;
  if (points.size() != 3)
    return CurveType::Bezier;
  const f32 cross = (points[1].y - points[0].y) * (points[2].x - points[0].x) -
                    (points[1].x - points[0].x) * (points[2].y - points[0].y);
  return std::abs(cross) < 1e-3f ? CurveType::Linear : type;
}

inline CurveType lazer_curve_type(std::span<const CurvePoint> points,
                                  CurveType                   type) {
  return type == CurveType::PerfectCurve && points.size() > 3
             ? CurveType::Bezier
             : type;
}

// Lazer's legacy rules for one segment of a pre-v128 path. `points` ends with
// the next segment's first point, if any; that point takes part in the curve
// type and geometry but cannot start an implicit segment, nor can the last
// of the segment's own `vertex_count` points.
inline bool calculate_legacy_slider_distance(std::span<const CurvePoint> points,
                                             size_t         vertex_count,
                                             CurveType      type,
                                             CurveDistance& distance,
                                             Arena*         arena) {
  type = legacy_curve_type(points, type);
  size_t begin = 0;
  for (size_t i = 1; i < points.size(); ++i) {
    if (points[i] != points[i - 1] || i >= vertex_count - 1 ||
        (type == CurveType::Catmull && i > 1)) {
      continue;
    }
    if (i - begin > 1 &&
        !curve_segment_distance(points.subspan(begin, i - begin), type,
                                distance, arena)) {
      return false;
    }
    begin = i;
  }
  return curve_segment_distance(points.subspan(begin), type, distance, arena);
}

inline bool calculate_lazer_slider_distance(
    std::span<const CurvePoint>   points,
    std::span<const CurveSegment> segments,
    CurveType                     type,
    CurveDistance&                distance,
    Arena*                        arena) {
  if (segments.empty()) {
    type = lazer_curve_type(points, type);
    size_t begin = 0;
    for (size_t i = 1; i < points.size(); ++i) {
      if (points[i] != points[i - 1] || i == points.size() - 1)
        continue;
      if (i - begin > 1 &&
          !curve_segment_distance(points.subspan(begin, i - begin), type,
                                  distance, arena)) {
        return false;
      }
      begin = i;
    }
    return curve_segment_distance(points.subspan(begin), type, distance, arena);
  }

  for (size_t i = 0; i < segments.size(); ++i) {
    const auto&  source = segments[i];
    const size_t start = source.point_begin + (i == 0 ? 0 : 1);
    const size_t count = source.point_count + (i == 0 ? 1 : 0);
    const auto   segment_points = points.subspan(start, count);
    const auto   segment_type = lazer_curve_type(segment_points, source.type);
    distance.begin_segment();
    if (!approximate_curve_segment(segment_points, segment_type, source.degree,
                                   distance, arena)) {
      return false;
    }
  }
  return true;
}

// Calls visit(points, vertex_count, type, continues_path) for each segment of
// a pre-v128 path, which has explicit ones only in lazer mode. Each segment's
// points end with the next one's first.
template <typename Visit>
inline bool for_each_legacy_segment(std::span<const CurvePoint>   points,
                                    std::span<const CurveSegment> segments,
                                    CurveType                     type,
                                    Visit                         visit) {
  if (segments.empty())
    return visit(points, points.size(), type, false);
  for (size_t i = 0; i < segments.size(); ++i) {
    const auto&  source = segments[i];
    const size_t start = source.point_begin + (i == 0 ? 0 : 1);
    const size_t count = source.point_count + (i == 0 ? 1 : 0);
    const size_t end_point = i + 1 < segments.size() ? 1 : 0;
    if (!visit(points.subspan(start, count), count - end_point, source.type,
               i > 0))
      return false;
  }
  return true;
}

// A non-degenerate final linear edge can always reach the declared length.
// No approximation or scratch allocation is needed to establish its distance.
inline bool reaches_declared_length(const Beatmap&   map,
                                    const HitObject& object) {
  const auto& slider = map.sliders[object.slider];
  const auto  control_points =
      map.slider_points.subspan(slider.point_begin, slider.point_count);
  // A NaN length, like zero or less, leaves the path its natural length.
  if (!(slider.length > 0) || control_points.empty())
    return false;
  const auto last = control_points.back();
  const auto previous = control_points.size() > 1
                            ? control_points[control_points.size() - 2]
                            : SliderPoint{object.x, object.y};
  return last.x != previous.x || last.y != previous.y;
}

inline f64 slider_distance(const Beatmap&   map,
                           Client           client,
                           const HitObject& object,
                           Arena*           arena) {
  const auto& slider = map.sliders[object.slider];
  if (reaches_declared_length(map, object))
    return slider.length;
  const auto control_points =
      map.slider_points.subspan(slider.point_begin, slider.point_count);
  const TempArena temp{arena};
  auto* points = arena_push_array<CurvePoint>(arena, control_points.size() + 1);
  if (!points)
    return 0.f;
  points[0] = {};
  for (size_t i = 0; i < control_points.size(); ++i)
    points[i + 1] = {static_cast<f32>(control_points[i].x - object.x),
                     static_cast<f32>(control_points[i].y - object.y)};
  const size_t                      count = control_points.size() + 1;
  CurveDistance                     distance;
  const std::span<const CurvePoint> relative_points{points, count};
  const auto                        segments =
      map.slider_segments.subspan(slider.segment_begin, slider.segment_count);
  const bool calculated =
      reads_lazer_format(map.format_version, client)
          ? calculate_lazer_slider_distance(relative_points, segments,
                                            slider.curve_type, distance, arena)
          : for_each_legacy_segment(
                relative_points, segments, slider.curve_type,
                [&](std::span<const CurvePoint> points, size_t vertex_count,
                    CurveType type, bool) {
                  return calculate_legacy_slider_distance(
                      points, vertex_count, type, distance, arena);
                });
  if (!calculated)
    return 0.f;
  // A missing/zero declared length uses the natural path. Otherwise osu! trims
  // or extends it, except when a duplicate final vertex prevents extension.
  if (slider.length > 0 && distance.count > 1 &&
      !(distance.last == distance.previous && slider.length > distance.length))
    return slider.length;
  return distance.length;
}

// The vertices are the result arena's newest allocation: nothing else is
// pushed there until the path is complete, so each growth step extends the
// array in place.
struct CurveVertices {
  Arena*      arena;
  CurvePoint* begin = nullptr;
  CurvePoint* end = nullptr;
  CurvePoint* capacity_end = nullptr;
  bool        first_in_segment = true;
  bool        failed = false;

  void begin_segment() { first_in_segment = true; }

  size_t count() const { return static_cast<size_t>(end - begin); }

  FOSU_ALWAYS_INLINE void append(CurvePoint point) {
    const bool shared = first_in_segment && end != begin && end[-1] == point;
    first_in_segment = false;
    if (shared || (end == capacity_end && !grow()))
      return;
    *end++ = point;
  }

  FOSU_NOINLINE bool grow() {
    const size_t added = begin ? count() : 64;
    auto*        more = arena_push_array<CurvePoint>(arena, added);
    if (!more || (begin && more != capacity_end)) {
      failed = true;
      return false;
    }
    if (!begin)
      begin = end = more;
    capacity_end = more + added;
    return true;
  }
};

// See calculate_legacy_slider_distance. A segment after the first starts at
// the previous one's end, so it never repeats that vertex.
inline bool calculate_legacy_slider_curve(std::span<const CurvePoint> points,
                                          size_t         vertex_count,
                                          bool           continues_path,
                                          CurveType      type,
                                          CurveVertices& curve,
                                          Arena*         arena,
                                          f64*           optimised_length) {
  type = legacy_curve_type(points, type);
  size_t begin = 0;
  for (size_t i = 1; i <= points.size(); ++i) {
    if (i < points.size() &&
        (points[i] != points[i - 1] || i >= vertex_count - 1 ||
         (type == CurveType::Catmull && i > 1))) {
      continue;
    }
    if (i == points.size() || i - begin > 1) {
      const bool several_points = i - begin > 1;
      const bool after_previous_segment = continues_path && begin == 0;
      curve.first_in_segment = several_points || after_previous_segment;
      if (!approximate_curve_segment(points.subspan(begin, i - begin), type,
                                     std::nullopt, curve, arena,
                                     optimised_length) ||
          curve.failed) {
        return false;
      }
    }
    begin = i;
  }
  return true;
}

inline bool calculate_lazer_slider_curve(std::span<const CurvePoint>   points,
                                         std::span<const CurveSegment> segments,
                                         CurveType                     type,
                                         CurveVertices&                curve,
                                         Arena*                        arena,
                                         f64* optimised_length) {
  if (segments.empty()) {
    type = lazer_curve_type(points, type);
    size_t begin = 0;
    for (size_t i = 1; i <= points.size(); ++i) {
      if (i < points.size() &&
          (points[i] != points[i - 1] || i == points.size() - 1)) {
        continue;
      }
      if (i == points.size() || i - begin > 1) {
        curve.first_in_segment = i - begin > 1;
        if (!approximate_curve_segment(points.subspan(begin, i - begin), type,
                                       std::nullopt, curve, arena,
                                       optimised_length) ||
            curve.failed) {
          return false;
        }
      }
      begin = i;
    }
    return true;
  }

  for (size_t i = 0; i < segments.size(); ++i) {
    const auto&  source = segments[i];
    const size_t start = source.point_begin + (i == 0 ? 0 : 1);
    const size_t count = source.point_count + (i == 0 ? 1 : 0);
    const auto   segment_points = points.subspan(start, count);
    const auto   segment_type = lazer_curve_type(segment_points, source.type);
    curve.begin_segment();
    if (!approximate_curve_segment(segment_points, segment_type, source.degree,
                                   curve, arena, optimised_length) ||
        curve.failed) {
      return false;
    }
  }
  return true;
}

inline std::optional<SliderPath> calculate_slider_path(const Beatmap&   map,
                                                       Client           client,
                                                       const HitObject& object,
                                                       Arena* result_arena,
                                                       Arena* scratch_arena) {
  const auto& slider = map.sliders[object.slider];
  const auto  control_points =
      map.slider_points.subspan(slider.point_begin, slider.point_count);
  const TempArena work{scratch_arena};
  auto*           points =
      arena_push_array<CurvePoint>(scratch_arena, control_points.size() + 1);
  if (!points)
    return std::nullopt;
  points[0] = {};
  for (size_t i = 0; i < control_points.size(); ++i)
    points[i + 1] = {static_cast<f32>(control_points[i].x - object.x),
                     static_cast<f32>(control_points[i].y - object.y)};
  const size_t  count = control_points.size() + 1;
  CurveVertices curve{result_arena};
  // The first typed control point is itself a one-vertex segment in osu!.
  // Circular approximation can produce a slightly different first vertex.
  if (count > 1 && points[0] != points[1])
    curve.append(points[0]);
  const std::span<const CurvePoint> relative_points{points, count};
  const auto                        segments =
      map.slider_segments.subspan(slider.segment_begin, slider.segment_count);
  f64        optimised = 0;
  f64* const optimised_length =
      uses_lazer_standard_sliders(map, client) ? &optimised : nullptr;
  const bool calculated =
      reads_lazer_format(map.format_version, client)
          ? calculate_lazer_slider_curve(relative_points, segments,
                                         slider.curve_type, curve,
                                         scratch_arena, optimised_length)
          : for_each_legacy_segment(
                relative_points, segments, slider.curve_type,
                [&](std::span<const CurvePoint> points, size_t vertex_count,
                    CurveType type, bool continues_path) {
                  return calculate_legacy_slider_curve(
                      points, vertex_count, continues_path, type, curve,
                      scratch_arena, optimised_length);
                });
  if (!calculated)
    return std::nullopt;
  // Release the vertex array's unused capacity; the lengths follow it.
  arena_pop_to(result_arena,
               static_cast<size_t>(reinterpret_cast<u8*>(curve.end) -
                                   reinterpret_cast<u8*>(result_arena)));
  auto* output = curve.begin;
  auto* lengths = arena_push_array<f64>(result_arena, curve.count());
  if (!lengths)
    return std::nullopt;
  // osu! starts the running length at what Catmull simplification left out,
  // so every length after the first includes it.
  lengths[0] = 0;
  f64 length = optimised;
  for (size_t i = 1; i < curve.count(); ++i)
    lengths[i] = length += (output[i] - output[i - 1]).length();
  size_t    end = curve.count() - 1;
  const f64 expected = slider.length;
  if (expected > 0 && end && expected != lengths[end] &&
      !(expected > lengths[end] && output[end] == output[end - 1])) {
    while (end > 1 && lengths[end - 1] >= expected)
      --end;
    const auto edge = output[end] - output[end - 1];
    // osuTK normalises by multiplying with the length's reciprocal.
    output[end] =
        output[end - 1] + (edge * (1.0f / edge.length())) *
                              static_cast<f32>(expected - lengths[end - 1]);
    lengths[end] = expected;
  }
  return SliderPath{{output, end + 1}, {lengths, end + 1}, {}};
}

inline bool has_catmull_segment(const Beatmap& map, const Slider& slider) {
  if (slider.segment_count == 0)
    return slider.curve_type == CurveType::Catmull;
  const auto segments =
      map.slider_segments.subspan(slider.segment_begin, slider.segment_count);
  return std::any_of(segments.begin(), segments.end(), [](const auto& segment) {
    return segment.type == CurveType::Catmull;
  });
}

inline bool set_slider_paths(Beatmap& map,
                             Client   client,
                             Arena*   result_arena,
                             Arena*   scratch_arena) {
  if (map.sliders.empty())
    return true;
  auto* paths = arena_push_array<SliderPath>(result_arena, map.sliders.size());
  if (!paths)
    return false;
  for (const auto& object : map.hit_objects) {
    if (object.slider == HitObject::kNoSlider)
      continue;
    const auto path =
        calculate_slider_path(map, client, object, result_arena, scratch_arena);
    if (!path)
      return false;
    paths[object.slider] = *path;
  }
  map.slider_paths = {paths, map.sliders.size()};
  return true;
}

FOSU_FP_CONTRACT_OFF_END
}  // namespace fosu::internal
