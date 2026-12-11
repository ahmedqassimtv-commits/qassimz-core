#include "qcore/interchange/evaluator.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace qcore::interchange {

namespace {

[[nodiscard]] bool evaluate_clip_at(const clip_item& clip,
                                    std::int64_t t_ticks,
                                    std::int64_t& out_local_ticks,
                                    std::int64_t& out_source_ticks) noexcept {
  // Skip zero-length or negative-length timeline clips.
  if (clip.end_ticks <= clip.start_ticks) {
    return false;
  }
  // Skip invalid negative source in-point.
  if (clip.in_ticks < 0) {
    return false;
  }
  // Skip zero-length or negative-length explicit source trim ranges.
  if (clip.out_ticks != 0 && clip.out_ticks <= clip.in_ticks) {
    return false;
  }
  // Half-open timeline interval [start_ticks, end_ticks).
  if (t_ticks < clip.start_ticks || t_ticks >= clip.end_ticks) {
    return false;
  }
  const std::int64_t local_ticks = t_ticks - clip.start_ticks;
  const std::int64_t source_ticks = clip.in_ticks + local_ticks;
  // Half-open explicit source trim interval [in_ticks, out_ticks).
  if (clip.out_ticks > 0 && source_ticks >= clip.out_ticks) {
    return false;
  }
  out_local_ticks = local_ticks;
  out_source_ticks = source_ticks;
  return true;
}

}  // namespace

std::vector<active_clip> evaluate_timeline(const sequence& seq,
                                           rational_rate tick_rate,
                                           std::int64_t t_ticks) {
  std::vector<active_clip> active;
  if (tick_rate.num <= 0 || tick_rate.den <= 0) {
    return active;
  }
  if (t_ticks < 0 || seq.duration_ticks < 0) {
    return active;
  }
  if (seq.duration_ticks > 0 && t_ticks >= seq.duration_ticks) {
    return active;
  }

  // Pass 1: count active clips so we allocate at most once (zero when empty).
  std::size_t active_count = 0;
  for (const auto& trk : seq.tracks) {
    for (const auto& clip : trk.clips) {
      std::int64_t local_ticks = 0;
      std::int64_t source_ticks = 0;
      if (evaluate_clip_at(clip, t_ticks, local_ticks, source_ticks)) {
        ++active_count;
      }
    }
  }
  if (active_count == 0) {
    return active;
  }

  // Pass 2: populate in stable track order and clip order within each track.
  active.reserve(active_count);
  for (const auto& trk : seq.tracks) {
    for (const auto& clip : trk.clips) {
      std::int64_t local_ticks = 0;
      std::int64_t source_ticks = 0;
      if (evaluate_clip_at(clip, t_ticks, local_ticks, source_ticks)) {
        active.push_back(active_clip{
            .clip_id = clip.id,
            .track_id = trk.id,
            .kind = trk.kind,
            .track_index = trk.index,
            .source_ticks = source_ticks,
            .local_ticks = local_ticks,
            .effects = std::span<const effect_ref>{clip.effects},
        });
      }
    }
  }
  return active;
}

}  // namespace qcore::interchange
