#pragma once

// qcore::doc::commands -- ORDER 65 item 3: the four commands over the property
// model (Stage D).
//
// Each is a qcore::doc::command subclass and honours the contract in
// command.hpp: redo() and undo() are atomic (a failure leaves the document
// exactly as it was), exactly invertible, and nothing throws.
//
// Merge: a continuous drag is one undo step, not two hundred. set_property and
// move_clip carry the document's merge token for their target, so two commands
// that touch the same property of the same object merge, and the merged command
// undoes to the value the property held before the first of them. add_keyframe
// and remove_keyframe never merge: each is an edit a user expects to undo on
// its own.
//
// A clip, in this model, is an object whose class carries a start-position
// property. move_clip writes that property and leaves every other property
// (duration, in, out) alone, so the clip keeps its length. Item 4's reader is
// what fills the property from a project file; this module does not invent a
// clip type, because section 4.3 of the order keeps sequence, track and clip
// in qcore-interchange until the writer is modelled.

#include <cstdint>

#include "qcore/doc/command.hpp"
#include "qcore/doc/document.hpp"
#include "qcore/interchange/model.hpp"
#include "qcore/project/keyframe.hpp"
#include "qcore/project/object.hpp"
#include "qcore/project/property.hpp"
#include "qcore/result.hpp"

namespace qcore::doc {

// Sets one property of one object to a value.
//
// redo() refuses an object reference that names no row (the project module's
// kDanglingReference) and a property id the object's set does not hold
// (kUnknownProperty); either way the set is untouched.
class set_property final : public command {
public:
  set_property(document& target, project::object_ref object,
               project::property_id property, project::property_value value);

  [[nodiscard]] result<void> redo() override;
  [[nodiscard]] result<void> undo() override;
  [[nodiscard]] bool merge_with(const command& other) override;
  [[nodiscard]] int merge_id() const noexcept override;

private:
  document* target_;
  project::object_ref object_;
  project::property_id property_;
  project::property_value value_;
  project::property_value prior_;
  bool has_prior_ = false;
  int merge_id_ = kNoMergeId;
};

// Adds one keyframe to a property's track, creating the track when the property
// has none yet (which is what makes it time-varying).
//
// redo() refuses a second keyframe at a position the track already holds
// (kInvalidArgument) and leaves the track untouched.
class add_keyframe final : public command {
public:
  add_keyframe(document& target, project::object_ref object,
               project::property_id property, project::keyframe key);

  [[nodiscard]] result<void> redo() override;
  [[nodiscard]] result<void> undo() override;

private:
  document* target_;
  project::object_ref object_;
  project::property_id property_;
  project::keyframe key_;
  bool created_track_ = false;
};

// Removes the keyframe at one position, remembering its value and its
// interpolation mode so undo puts back exactly that keyframe.
//
// redo() refuses a position the track does not hold (kDocNoKeyframeAtPosition)
// and leaves the track untouched.
class remove_keyframe final : public command {
public:
  remove_keyframe(document& target, project::object_ref object,
                  project::property_id property, std::int64_t ticks);

  [[nodiscard]] result<void> redo() override;
  [[nodiscard]] result<void> undo() override;

private:
  document* target_;
  project::object_ref object_;
  project::property_id property_;
  std::int64_t ticks_ = 0;
  project::keyframe removed_;
  bool has_removed_ = false;
};

// Moves a clip to a new start tick by writing its start-position property.
//
// redo() refuses a dangling reference, a property the object does not hold, and
// a property whose current value is not an integer tick (kInvalidArgument): a
// position in this model is an integer tick, never a float second, so a real
// value here is a caller error rather than something to round.
class move_clip final : public command {
public:
  move_clip(document& target, project::object_ref clip,
            project::property_id start_property, std::int64_t start_ticks);

  [[nodiscard]] result<void> redo() override;
  [[nodiscard]] result<void> undo() override;
  [[nodiscard]] bool merge_with(const command& other) override;
  [[nodiscard]] int merge_id() const noexcept override;

private:
  document* target_;
  project::object_ref clip_;
  project::property_id start_property_;
  std::int64_t start_ticks_ = 0;
  project::property_value prior_;
  bool has_prior_ = false;
  int merge_id_ = kNoMergeId;
};

// Applies one timeline verb's result to the document's timeline.
//
// The verb is a pure function on a track (qcore::interchange's timeline_edits)
// and this command does not re-implement any of it: it holds the track as it was
// and the track as the verb left it, and redo()/undo() swap one for the other.
// That is why every one of the nine verbs is exactly one undoable step and why
// none of them needs a transaction - a razor cannot half happen, because the
// only mutation is a whole-value swap that either happens or is refused before
// it starts.
//
// redo() refuses a document with no timeline (kDocNoTimeline), a track index out
// of range (kDocNoSuchTrack) and a track whose id, kind or index disagrees with
// the one at that position (kInvalidArgument): an edit must not silently land on
// a different track than the one the verb was computed against.
class timeline_edit final : public command {
public:
  timeline_edit(document& target, std::size_t track_index,
                interchange::track edited);

  [[nodiscard]] result<void> redo() override;
  [[nodiscard]] result<void> undo() override;

private:
  document* target_;
  std::size_t track_index_;
  interchange::track edited_;
  interchange::track prior_;
  bool has_prior_ = false;
};

}  // namespace qcore::doc
