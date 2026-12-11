// qcore::interchange::evaluator — pure, deterministic timeline evaluation at
// an integer tick position.
//
// Invariants:
//  * Pure and deterministic: no I/O, no decode, no GPU, no threads, no global
//    state.
//  * Half-open intervals: a clip is active at t_ticks iff
//      clip.start_ticks <= t_ticks && t_ticks < clip.end_ticks
//    and, when clip.out_ticks > 0, the computed source time also satisfies
//      clip.in_ticks <= source_ticks && source_ticks < clip.out_ticks.
//  * Zero-length and negative-length clips (end_ticks <= start_ticks,
//    in_ticks < 0, or out_ticks != 0 && out_ticks <= in_ticks) are skipped
//    deterministically.
//  * Overlapping clips on the same track are returned in stable track order
//    (tracks in stored order, clips within each track in stored order).
//  * Timeline bounds: t_ticks < 0 or (duration_ticks > 0 && t_ticks >=
//    duration_ticks) or duration_ticks < 0 or invalid tick_rate (num <= 0 ||
//    den <= 0) returns an empty vector.
//  * Allocation & complexity: O(T + C) time (T = tracks, C = total clips),
//    O(A) space (A = active clips). Performs at most one allocation per call
//    for the returned vector's buffer (zero allocations when A == 0); all
//    string_view and span fields borrow from the input sequence.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "qcore/interchange/model.hpp"

namespace qcore::interchange {

struct active_clip {
  std::string_view clip_id;
  std::string_view track_id;
  track_kind kind = track_kind::video;
  std::uint32_t track_index = 0;
  std::int64_t source_ticks = 0;
  std::int64_t local_ticks = 0;
  // Ordered non-owning view of the clip's effects (borrows from sequence).
  std::span<const effect_ref> effects;

  bool operator==(const active_clip& other) const noexcept {
    return clip_id == other.clip_id && track_id == other.track_id &&
           kind == other.kind && track_index == other.track_index &&
           source_ticks == other.source_ticks &&
           local_ticks == other.local_ticks &&
           effects.data() == other.effects.data() &&
           effects.size() == other.effects.size();
  }
};

// Evaluates `seq` at `t_ticks` with `tick_rate`, returning all active clips in
// deterministic track and clip order. Returned views borrow from `seq` and
// remain valid as long as `seq` is not mutated or destroyed.
[[nodiscard]] std::vector<active_clip> evaluate_timeline(
    const sequence& seq, rational_rate tick_rate, std::int64_t t_ticks);

}  // namespace qcore::interchange
