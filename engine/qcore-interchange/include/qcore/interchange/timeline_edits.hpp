// qcore::interchange::timeline_edits — the nine timeline verbs, as pure
// functions on one track (E1: "be edited").
//
// Each verb is a pure function of (track, selection, delta) that returns the
// edited track or an error. Nothing here mutates, allocates a document, touches
// undo or knows about a project file: qcore-doc's timeline_edit command applies
// one of these and swaps the track, which is what makes every verb exactly one
// undoable step, exact and atomic by construction rather than by care.
//
// Invariants, stated as what moves. The covering invariant for all nine: no two
// clips on a track ever overlap, a clip is never left with a duration of zero
// (an edit that would leave nothing is refused - removal is lift or extract),
// and the set of ticks the track covers changes only in the way the verb names.
//
//   insert     the clip lands at the edit point; every clip starting at or after
//              it moves right by the inserted duration. No duration, media
//              offset or other position changes. Track length grows by the
//              inserted duration when the clip lands at or before the end.
//   overwrite  the clip lands at the edit point and whatever it covers is
//              trimmed, split or removed; nothing moves. Track length can only
//              shrink, and only at the tail.
//   lift       the clip is removed and the gap it leaves stays. Nothing moves.
//   extract    the clip is removed and every later clip moves left by the span
//              it covered. The covered span disappears.
//   ripple     moving one edge of a clip moves every later clip by the same
//              delta, so the track stays gapless after the edit point. Only the
//              trimmed clip's own in or out changes besides that.
//   roll       the boundary between two adjacent clips moves: the left clip's
//              out and the right clip's in change by the same delta. Nothing
//              else on the track moves and the track length is unchanged.
//   slip       the clip's in and out move inside its media by the same delta;
//              its start and end on the timeline do not change and its
//              neighbours do not move.
//   slide      the clip moves on the timeline; the previous clip's out and the
//              next clip's in change by the same delta so the track stays
//              gapless; the slid clip's own in and out are unchanged.
//   razor      one clip becomes two at a tick, the left keeping [start, tick)
//              and the right [tick, end) with in adjusted by the split. The
//              covered span is unchanged and no gap is created.
//
// The four verbs that change the sequence's own duration are insert (grows when
// the clip lands at or before the current end), overwrite (shrinks when it
// covers the tail), extract (shrinks by the extracted span) and ripple (grows or
// shrinks by the delta). lift, roll, slip, slide and razor never change it.
//
// Refusals are returned errors, never clamps and never assertions: a clamp turns
// "this edit is impossible" into "this edit did something slightly different",
// which is worse than failing. The codes live in
// qcore::interchange::errors (5001-5099).
//
// Preconditions checked rather than assumed: the track's clips are ordered by
// start_ticks and non-overlapping (kEditTrackNotOrdered otherwise), ids are
// unique within the track, and a tick position is never negative.

#pragma once

#include <cstdint>
#include <string_view>

#include "qcore/interchange/model.hpp"
#include "qcore/result.hpp"

namespace qcore::interchange {

// What a slip needs: the clip, how far to move its media window, and the media's
// own duration. The last two are the same type, so they are named fields rather
// than adjacent arguments - the module's convention since REG-236, and the reason
// is not style: two int64s in a row are swapped by mistake and the compiler says
// nothing.
struct slip_request {
  std::string_view clip_id;
  std::int64_t delta_ticks = 0;
  std::int64_t media_duration_ticks = 0;
};

// Which edge of a clip a ripple trim moves.
enum class clip_edge : std::uint8_t {
  in = 0,
  out = 1,
};

// Places `clip` at `at_ticks` and pushes every clip that starts at or after that
// tick to the right by the clip's duration.
[[nodiscard]] qcore::result<track> insert_clip(track source, clip_item clip,
                                               std::int64_t at_ticks);

// Places `clip` at `at_ticks` and trims, splits or removes whatever it covers.
[[nodiscard]] qcore::result<track> overwrite_clip(track source, clip_item clip,
                                                  std::int64_t at_ticks);

// Removes the clip and leaves the gap.
[[nodiscard]] qcore::result<track> lift_clip(track source,
                                             std::string_view clip_id);

// Removes the clip and closes the gap by moving every later clip left.
[[nodiscard]] qcore::result<track> extract_clip(track source,
                                                std::string_view clip_id);

// Moves one edge of `clip_id` by `delta_ticks` and moves every later clip by the
// same delta.
[[nodiscard]] qcore::result<track> ripple_clip(track source,
                                               std::string_view clip_id,
                                               clip_edge edge,
                                               std::int64_t delta_ticks);

// Moves the boundary between `left_clip_id` and the clip that follows it.
// Refused at the last clip of a track: there is no boundary to move.
[[nodiscard]] qcore::result<track> roll_clip(track source,
                                             std::string_view left_clip_id,
                                             std::int64_t delta_ticks);

// Moves the clip's in and out inside its media. Refused when the delta runs past
// the media's handle, which is why the request carries the media's own duration:
// a slip without it cannot know whether the move is possible.
[[nodiscard]] qcore::result<track> slip_clip(track source,
                                             const slip_request& request);

// Moves the clip along the timeline, trimming the previous clip's out and the
// next clip's in by the same delta. Refused at either end of a track: there is
// no neighbour to borrow from.
[[nodiscard]] qcore::result<track> slide_clip(track source,
                                              std::string_view clip_id,
                                              std::int64_t delta_ticks);

// Splits `clip_id` at `at_ticks` into itself and `right_clip_id`. Refused at a
// tick that is already the clip's own boundary, because a silent no-op looks
// exactly like a successful edit to whoever called it.
[[nodiscard]] qcore::result<track> razor_clip(track source,
                                              std::string_view clip_id,
                                              std::int64_t at_ticks,
                                              std::string_view right_clip_id);

}  // namespace qcore::interchange
