// qcore::interchange::timeline_edits — see the header for the invariants.

#include "qcore/interchange/timeline_edits.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/interchange/errors.hpp"

namespace qcore::interchange {
namespace {

[[nodiscard]] qcore::result<track> refuse_track(int code, std::string message) {
  return qcore::result<track>::err(errors::make_error(code, std::move(message)));
}

[[nodiscard]] qcore::result<void> refuse_void(int code, std::string message) {
  return qcore::result<void>::err(errors::make_error(code, std::move(message)));
}

[[nodiscard]] std::string with_id(const char* prefix, std::string_view id,
                                 const char* suffix) {
  std::string message(prefix);
  message.append(id);
  message.append(suffix);
  return message;
}

[[nodiscard]] std::int64_t length_of(const clip_item& clip) noexcept {
  return clip.end_ticks - clip.start_ticks;
}

// Every verb checks this rather than assuming it: on an unordered track "the
// next clip" means something other than what the caller thinks, and a silent
// wrong answer is the failure mode this module exists to remove.
[[nodiscard]] bool ordered_and_disjoint(const track& source) {
  for (std::size_t i = 1; i < source.clips.size(); ++i) {
    if (source.clips[i].start_ticks < source.clips[i - 1].end_ticks) {
      return false;
    }
  }
  for (const clip_item& clip : source.clips) {
    if (clip.start_ticks < 0 || length_of(clip) <= 0) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] std::optional<std::size_t> find_clip(const track& source,
                                                   std::string_view id) {
  for (std::size_t i = 0; i < source.clips.size(); ++i) {
    if (source.clips[i].id == id) {
      return i;
    }
  }
  return std::nullopt;
}

[[nodiscard]] bool has_id(const track& source, std::string_view id) {
  return find_clip(source, id).has_value();
}

// A clip a verb has shortened to nothing is removed, never kept as an empty
// range. The verbs that could produce one refuse first (kEditEmptyResult), so
// this only ever fires for a clip an overwrite has covered completely.
void drop_if_empty(track& edited) {
  edited.clips.erase(std::remove_if(edited.clips.begin(), edited.clips.end(),
                                    [](const clip_item& clip) {
                                      return length_of(clip) <= 0;
                                    }),
                     edited.clips.end());
}

void keep_ordered(track& edited) {
  std::stable_sort(edited.clips.begin(), edited.clips.end(),
                   [](const clip_item& left, const clip_item& right) {
                     return left.start_ticks < right.start_ticks;
                   });
}

[[nodiscard]] qcore::result<void> check_preconditions(const track& source) {
  if (!ordered_and_disjoint(source)) {
    return refuse_void(errors::kEditTrackNotOrdered,
                       "track clips are not ordered, disjoint and non-empty");
  }
  return qcore::result<void>::ok();
}

}  // namespace

qcore::result<track> insert_clip(track source, clip_item clip,
                                 std::int64_t at_ticks) {
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  if (at_ticks < 0) {
    return refuse_track(qcore::errors::kInvalidArgument,
                        "insert position is negative");
  }
  if (length_of(clip) <= 0) {
    return refuse_track(errors::kEditEmptyResult,
                        "inserted clip has no duration");
  }
  if (has_id(source, clip.id)) {
    return refuse_track(errors::kEditDuplicateId,
                        with_id("a clip with id '", clip.id,
                                    "' is already on the track"));
  }

  const std::int64_t span = length_of(clip);
  // A clip that straddles the insert point is split first, exactly as a razor
  // would split it, and its right half moves with everything after it. Without
  // that the inserted clip would land on top of a clip that already covers
  // those ticks, and the track would be left overlapping.
  std::vector<clip_item> rebuilt;
  rebuilt.reserve(source.clips.size() + 2);
  for (clip_item& existing : source.clips) {
    if (existing.start_ticks >= at_ticks) {
      existing.start_ticks += span;
      existing.end_ticks += span;
      rebuilt.push_back(std::move(existing));
      continue;
    }
    if (existing.end_ticks <= at_ticks) {
      rebuilt.push_back(std::move(existing));
      continue;
    }
    clip_item right = existing;
    right.id = existing.id + ".b";
    if (has_id(source, right.id) || right.id == clip.id) {
      return refuse_track(errors::kEditDuplicateId,
                          with_id("the split id '", right.id,
                                      "' is already in use"));
    }
    right.start_ticks = at_ticks + span;
    right.end_ticks = existing.end_ticks + span;
    right.in_ticks = existing.in_ticks + (at_ticks - existing.start_ticks);
    existing.end_ticks = at_ticks;
    rebuilt.push_back(std::move(existing));
    rebuilt.push_back(std::move(right));
  }
  clip.start_ticks = at_ticks;
  clip.end_ticks = at_ticks + span;
  rebuilt.push_back(std::move(clip));
  source.clips = std::move(rebuilt);
  keep_ordered(source);
  return qcore::result<track>::ok(std::move(source));
}

qcore::result<track> overwrite_clip(track source, clip_item clip,
                                    std::int64_t at_ticks) {
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  if (at_ticks < 0) {
    return refuse_track(qcore::errors::kInvalidArgument,
                        "overwrite position is negative");
  }
  const std::int64_t span = length_of(clip);
  if (span <= 0) {
    return refuse_track(errors::kEditEmptyResult,
                        "overwriting clip has no duration");
  }
  if (has_id(source, clip.id)) {
    return refuse_track(errors::kEditDuplicateId,
                        with_id("a clip with id '", clip.id,
                                    "' is already on the track"));
  }

  const std::int64_t cover_start = at_ticks;
  const std::int64_t cover_end = at_ticks + span;
  std::vector<clip_item> kept;
  kept.reserve(source.clips.size() + 2);
  for (clip_item& existing : source.clips) {
    if (existing.end_ticks <= cover_start || existing.start_ticks >= cover_end) {
      kept.push_back(std::move(existing));
      continue;
    }
    const bool head_covered = existing.start_ticks >= cover_start;
    const bool tail_covered = existing.end_ticks <= cover_end;
    if (head_covered && tail_covered) {
      continue;  // covered completely: removed
    }
    if (!head_covered && !tail_covered) {
      // The overwrite lands in the middle: the tail becomes its own clip with
      // its media offset advanced by the ticks cut from its head, so the
      // picture does not jump.
      clip_item tail = existing;
      tail.id = existing.id + ".b";
      if (has_id(source, tail.id) || tail.id == clip.id) {
        return refuse_track(errors::kEditDuplicateId,
                            with_id("the split tail id '", tail.id,
                                        "' is already in use"));
      }
      tail.start_ticks = cover_end;
      tail.in_ticks = existing.in_ticks + (cover_end - existing.start_ticks);
      existing.end_ticks = cover_start;
      kept.push_back(std::move(existing));
      kept.push_back(std::move(tail));
      continue;
    }
    if (tail_covered) {
      existing.end_ticks = cover_start;  // the head survives
      kept.push_back(std::move(existing));
      continue;
    }
    // The head is covered: what remains starts where the overwrite ends, and
    // its media offset moves with it.
    existing.in_ticks = existing.in_ticks + (cover_end - existing.start_ticks);
    existing.start_ticks = cover_end;
    kept.push_back(std::move(existing));
  }

  clip.start_ticks = cover_start;
  clip.end_ticks = cover_end;
  kept.push_back(std::move(clip));
  source.clips = std::move(kept);
  drop_if_empty(source);
  keep_ordered(source);
  return qcore::result<track>::ok(std::move(source));
}

qcore::result<track> lift_clip(track source, std::string_view clip_id) {
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  const std::optional<std::size_t> position = find_clip(source, clip_id);
  if (!position) {
    return refuse_track(errors::kEditUnknownClip,
                        with_id("no clip with id '", clip_id, "' on the track"));
  }
  source.clips.erase(source.clips.begin() +
                     static_cast<std::ptrdiff_t>(*position));
  return qcore::result<track>::ok(std::move(source));
}

qcore::result<track> extract_clip(track source, std::string_view clip_id) {
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  const std::optional<std::size_t> position = find_clip(source, clip_id);
  if (!position) {
    return refuse_track(errors::kEditUnknownClip,
                        with_id("no clip with id '", clip_id, "' on the track"));
  }
  const std::int64_t gap = length_of(source.clips[*position]);
  const std::int64_t removed_start = source.clips[*position].start_ticks;
  source.clips.erase(source.clips.begin() +
                     static_cast<std::ptrdiff_t>(*position));
  for (clip_item& later : source.clips) {
    if (later.start_ticks >= removed_start) {
      later.start_ticks -= gap;
      later.end_ticks -= gap;
    }
  }
  return qcore::result<track>::ok(std::move(source));
}

qcore::result<track> ripple_clip(track source, std::string_view clip_id,
                                 clip_edge edge, std::int64_t delta_ticks) {
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  const std::optional<std::size_t> position = find_clip(source, clip_id);
  if (!position) {
    return refuse_track(errors::kEditUnknownClip,
                        with_id("no clip with id '", clip_id, "' on the track"));
  }
  if (delta_ticks == 0) {
    return refuse_track(qcore::errors::kInvalidArgument,
                        "ripple delta is zero");
  }
  clip_item& trimmed = source.clips[*position];
  const std::int64_t old_start = trimmed.start_ticks;
  const std::int64_t old_end = trimmed.end_ticks;
  const std::int64_t grown =
      edge == clip_edge::in ? -delta_ticks : delta_ticks;
  if (length_of(trimmed) + grown <= 0) {
    return refuse_track(errors::kEditEmptyResult,
                        "the ripple trim would leave no clip; use lift or "
                        "extract to remove one");
  }
  if (edge == clip_edge::in) {
    if (old_start + delta_ticks < 0) {
      return refuse_track(errors::kEditEmptyResult,
                          "the ripple trim would start before tick zero");
    }
    trimmed.start_ticks += delta_ticks;
    trimmed.in_ticks += delta_ticks;
  } else {
    trimmed.end_ticks += delta_ticks;
  }
  // Everything after the edit point moves with the edge, so the track stays
  // gapless there. The trimmed clip itself does not move.
  for (clip_item& later : source.clips) {
    if (&later == &trimmed) {
      continue;
    }
    const std::int64_t boundary = edge == clip_edge::in ? old_start : old_end;
    if (later.start_ticks >= boundary) {
      later.start_ticks += delta_ticks;
      later.end_ticks += delta_ticks;
    }
  }
  keep_ordered(source);
  return qcore::result<track>::ok(std::move(source));
}

qcore::result<track> roll_clip(track source, std::string_view left_clip_id,
                               std::int64_t delta_ticks) {
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  const std::optional<std::size_t> position = find_clip(source, left_clip_id);
  if (!position) {
    return refuse_track(errors::kEditUnknownClip,
                        with_id("no clip with id '", left_clip_id, "' on the track"));
  }
  if (*position + 1 >= source.clips.size()) {
    return refuse_track(errors::kEditNoBoundary,
                        "the last clip on a track has no boundary to roll");
  }
  if (delta_ticks == 0) {
    return refuse_track(qcore::errors::kInvalidArgument,
                        "roll delta is zero");
  }
  clip_item& left = source.clips[*position];
  clip_item& right = source.clips[*position + 1];
  if (length_of(left) + delta_ticks <= 0 ||
      length_of(right) - delta_ticks <= 0) {
    return refuse_track(errors::kEditEmptyResult,
                        "the roll would leave one of the two clips empty");
  }
  left.end_ticks += delta_ticks;
  right.start_ticks += delta_ticks;
  right.in_ticks += delta_ticks;
  return qcore::result<track>::ok(std::move(source));
}

qcore::result<track> slip_clip(track source, const slip_request& request) {
  const std::string_view clip_id = request.clip_id;
  const std::int64_t delta_ticks = request.delta_ticks;
  const std::int64_t media_duration_ticks = request.media_duration_ticks;
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  const std::optional<std::size_t> position = find_clip(source, clip_id);
  if (!position) {
    return refuse_track(errors::kEditUnknownClip,
                        with_id("no clip with id '", clip_id, "' on the track"));
  }
  if (delta_ticks == 0) {
    return refuse_track(qcore::errors::kInvalidArgument,
                        "slip delta is zero");
  }
  if (media_duration_ticks <= 0) {
    return refuse_track(qcore::errors::kInvalidArgument,
                        "slip needs the media's own duration to know its "
                        "handle");
  }
  clip_item& clip = source.clips[*position];
  const std::int64_t new_in = clip.in_ticks + delta_ticks;
  const std::int64_t new_out =
      clip.out_ticks > 0 ? clip.out_ticks + delta_ticks : 0;
  if (new_in < 0) {
    return refuse_track(errors::kEditNoHandle,
                        "the slip would run past the head of the media");
  }
  if (new_out > 0 && new_out > media_duration_ticks) {
    return refuse_track(errors::kEditNoHandle,
                        "the slip would run past the tail of the media");
  }
  if (new_out > 0 && new_out <= new_in) {
    return refuse_track(errors::kEditEmptyResult,
                        "the slip would leave no media between in and out");
  }
  clip.in_ticks = new_in;
  if (new_out > 0) {
    clip.out_ticks = new_out;
  }
  return qcore::result<track>::ok(std::move(source));
}

qcore::result<track> slide_clip(track source, std::string_view clip_id,
                                std::int64_t delta_ticks) {
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  const std::optional<std::size_t> position = find_clip(source, clip_id);
  if (!position) {
    return refuse_track(errors::kEditUnknownClip,
                        with_id("no clip with id '", clip_id, "' on the track"));
  }
  if (*position == 0 || *position + 1 >= source.clips.size()) {
    return refuse_track(errors::kEditNoNeighbour,
                        "slide needs a clip on each side to borrow from");
  }
  if (delta_ticks == 0) {
    return refuse_track(qcore::errors::kInvalidArgument,
                        "slide delta is zero");
  }
  clip_item& previous = source.clips[*position - 1];
  clip_item& slid = source.clips[*position];
  clip_item& next = source.clips[*position + 1];
  if (length_of(previous) + delta_ticks <= 0 ||
      length_of(next) - delta_ticks <= 0) {
    return refuse_track(errors::kEditEmptyResult,
                        "the slide would leave a neighbour empty");
  }
  if (slid.start_ticks + delta_ticks < 0) {
    return refuse_track(errors::kEditEmptyResult,
                        "the slide would start before tick zero");
  }
  previous.end_ticks += delta_ticks;
  slid.start_ticks += delta_ticks;
  slid.end_ticks += delta_ticks;
  next.start_ticks += delta_ticks;
  next.in_ticks += delta_ticks;
  return qcore::result<track>::ok(std::move(source));
}

qcore::result<track> razor_clip(track source, std::string_view clip_id,
                                std::int64_t at_ticks,
                                std::string_view right_clip_id) {
  const qcore::result<void> pre = check_preconditions(source);
  if (!pre.has_value()) {
    return qcore::result<track>::err(pre.error());
  }
  const std::optional<std::size_t> position = find_clip(source, clip_id);
  if (!position) {
    return refuse_track(errors::kEditUnknownClip,
                        with_id("no clip with id '", clip_id, "' on the track"));
  }
  if (has_id(source, right_clip_id)) {
    return refuse_track(errors::kEditDuplicateId,
                        with_id("a clip with id '", right_clip_id,
                                    "' is already on the track"));
  }
  clip_item& left = source.clips[*position];
  if (at_ticks <= left.start_ticks || at_ticks >= left.end_ticks) {
    return refuse_track(errors::kEditEmptyResult,
                        "razor at a tick that is already a boundary of this "
                        "clip");
  }
  clip_item right = left;
  left.end_ticks = at_ticks;
  right.id = std::string(right_clip_id);
  right.start_ticks = at_ticks;
  right.in_ticks = left.in_ticks + (at_ticks - left.start_ticks);
  source.clips.insert(
      source.clips.begin() + static_cast<std::ptrdiff_t>(*position) + 1,
      std::move(right));
  return qcore::result<track>::ok(std::move(source));
}

}  // namespace qcore::interchange
