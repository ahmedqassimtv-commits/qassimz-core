#include "qcore/doc/commands.hpp"

#include <cstdint>
#include <utility>

#include "qcore/doc/errors.hpp"

namespace qcore::doc {
namespace {

// Merge-token kinds: a set_property and a move_clip that touch the same
// property are different edits and never merge.
constexpr std::uint32_t kSetPropertyKind = 1;
constexpr std::uint32_t kMoveClipKind = 2;

[[nodiscard]] result<void> command_error(int code, const char* message) {
  return result<void>::err(qcore::make_error(code, message, errors::kCategory));
}

}  // namespace

// --- set_property -----------------------------------------------------------

set_property::set_property(document& target, project::object_ref object,
                           project::property_id property,
                           project::property_value value)
    : target_(&target),
      object_(object),
      property_(property),
      value_(std::move(value)) {}

result<void> set_property::redo() {
  const auto position = target_->resolve(object_);
  if (!position.has_value()) {
    return result<void>::err(position.error());
  }
  auto properties = target_->properties(position.value());
  if (!properties.has_value()) {
    return result<void>::err(properties.error());
  }
  project::property_set& set = *properties.value();
  const project::property_value* current = set.value_of(property_);
  if (current == nullptr) {
    return command_error(project::errors::kUnknownProperty,
                         "property is not in the object's set");
  }
  if (!has_prior_) {
    prior_ = *current;
    has_prior_ = true;
  }
  auto assigned = set.assign(property_, value_);
  if (!assigned.has_value()) {
    return result<void>::err(assigned.error());
  }
  merge_id_ = target_->merge_token(kSetPropertyKind, position.value(),
                                   property_);
  return result<void>::ok();
}

result<void> set_property::undo() {
  if (!has_prior_) {
    return command_error(qcore::errors::kInternal, "undo before a redo");
  }
  const auto position = target_->resolve(object_);
  if (!position.has_value()) {
    return result<void>::err(position.error());
  }
  auto properties = target_->properties(position.value());
  if (!properties.has_value()) {
    return result<void>::err(properties.error());
  }
  auto assigned = properties.value()->assign(property_, prior_);
  if (!assigned.has_value()) {
    return result<void>::err(assigned.error());
  }
  return result<void>::ok();
}

bool set_property::merge_with(const command& other) {
  if (merge_id_ == kNoMergeId || other.merge_id() != merge_id_) {
    return false;
  }
  // The pushed command has already run, so the set holds the newest value; the
  // group's redo() must end there while its undo() still returns to prior_.
  const auto* same = dynamic_cast<const set_property*>(&other);
  if (same == nullptr) {
    return false;
  }
  value_ = same->value_;
  return true;
}

int set_property::merge_id() const noexcept {
  return merge_id_;
}

// --- add_keyframe -----------------------------------------------------------

add_keyframe::add_keyframe(document& target, project::object_ref object,
                           project::property_id property, project::keyframe key)
    : target_(&target),
      object_(object),
      property_(property),
      key_(std::move(key)) {}

result<void> add_keyframe::redo() {
  const auto position = target_->resolve(object_);
  if (!position.has_value()) {
    return result<void>::err(position.error());
  }
  created_track_ = target_->find_track(position.value(), property_) == nullptr;
  auto track = target_->track_or_create(position.value(), property_);
  if (!track.has_value()) {
    return result<void>::err(track.error());
  }
  auto inserted = track.value()->insert(key_);
  if (!inserted.has_value()) {
    // A refused insert must not leave the empty track this command created.
    if (created_track_) {
      target_->drop_track_if_empty(position.value(), property_);
    }
    return result<void>::err(inserted.error());
  }
  return result<void>::ok();
}

result<void> add_keyframe::undo() {
  const auto position = target_->resolve(object_);
  if (!position.has_value()) {
    return result<void>::err(position.error());
  }
  project::keyframe_track* track =
      target_->mutable_track(position.value(), property_);
  if (track == nullptr) {
    return command_error(qcore::errors::kInternal,
                         "the track this command added is gone");
  }
  if (!track->remove(key_.ticks)) {
    return command_error(qcore::errors::kInternal,
                         "the keyframe this command added is gone");
  }
  if (created_track_) {
    target_->drop_track_if_empty(position.value(), property_);
  }
  return result<void>::ok();
}

// --- remove_keyframe --------------------------------------------------------

remove_keyframe::remove_keyframe(document& target, project::object_ref object,
                                 project::property_id property,
                                 std::int64_t ticks)
    : target_(&target), object_(object), property_(property), ticks_(ticks) {}

result<void> remove_keyframe::redo() {
  const auto position = target_->resolve(object_);
  if (!position.has_value()) {
    return result<void>::err(position.error());
  }
  project::keyframe_track* track =
      target_->mutable_track(position.value(), property_);
  if (track == nullptr) {
    return command_error(errors::kDocNoKeyframeAtPosition,
                         "the property has no keyframes");
  }
  const project::keyframe* existing = track->at(ticks_);
  if (existing == nullptr) {
    return command_error(errors::kDocNoKeyframeAtPosition,
                         "no keyframe at that position");
  }
  removed_ = *existing;
  has_removed_ = true;
  track->remove(ticks_);
  return result<void>::ok();
}

result<void> remove_keyframe::undo() {
  if (!has_removed_) {
    return command_error(qcore::errors::kInternal, "undo before a redo");
  }
  const auto position = target_->resolve(object_);
  if (!position.has_value()) {
    return result<void>::err(position.error());
  }
  auto track = target_->track_or_create(position.value(), property_);
  if (!track.has_value()) {
    return result<void>::err(track.error());
  }
  auto inserted = track.value()->insert(removed_);
  if (!inserted.has_value()) {
    return result<void>::err(inserted.error());
  }
  return result<void>::ok();
}

// --- move_clip --------------------------------------------------------------

move_clip::move_clip(document& target, project::object_ref clip,
                     project::property_id start_property,
                     std::int64_t start_ticks)
    : target_(&target),
      clip_(clip),
      start_property_(start_property),
      start_ticks_(start_ticks) {}

result<void> move_clip::redo() {
  const auto position = target_->resolve(clip_);
  if (!position.has_value()) {
    return result<void>::err(position.error());
  }
  auto properties = target_->properties(position.value());
  if (!properties.has_value()) {
    return result<void>::err(properties.error());
  }
  project::property_set& set = *properties.value();
  const project::property_value* current = set.value_of(start_property_);
  if (current == nullptr) {
    return command_error(project::errors::kUnknownProperty,
                         "the clip has no start-position property");
  }
  if (current->kind() != project::value_kind::integer) {
    return command_error(qcore::errors::kInvalidArgument,
                         "the start-position property is not an integer tick");
  }
  if (!has_prior_) {
    prior_ = *current;
    has_prior_ = true;
  }
  auto assigned =
      set.assign(start_property_, project::property_value::integer(start_ticks_));
  if (!assigned.has_value()) {
    return result<void>::err(assigned.error());
  }
  merge_id_ = target_->merge_token(kMoveClipKind, position.value(),
                                   start_property_);
  return result<void>::ok();
}

result<void> move_clip::undo() {
  if (!has_prior_) {
    return command_error(qcore::errors::kInternal, "undo before a redo");
  }
  const auto position = target_->resolve(clip_);
  if (!position.has_value()) {
    return result<void>::err(position.error());
  }
  auto properties = target_->properties(position.value());
  if (!properties.has_value()) {
    return result<void>::err(properties.error());
  }
  auto assigned = properties.value()->assign(start_property_, prior_);
  if (!assigned.has_value()) {
    return result<void>::err(assigned.error());
  }
  return result<void>::ok();
}

bool move_clip::merge_with(const command& other) {
  if (merge_id_ == kNoMergeId || other.merge_id() != merge_id_) {
    return false;
  }
  const auto* same = dynamic_cast<const move_clip*>(&other);
  if (same == nullptr) {
    return false;
  }
  start_ticks_ = same->start_ticks_;
  return true;
}

int move_clip::merge_id() const noexcept {
  return merge_id_;
}


timeline_edit::timeline_edit(document& target, std::size_t track_index,
                             interchange::track edited)
    : target_(&target), track_index_(track_index), edited_(std::move(edited)) {}

result<void> timeline_edit::redo() {
  if (!has_prior_) {
    interchange::sequence* timeline = target_->mutable_timeline();
    if (timeline == nullptr) {
      return command_error(errors::kDocNoTimeline,
                           "the document owns no timeline");
    }
    if (track_index_ >= timeline->tracks.size()) {
      return command_error(errors::kDocNoSuchTrack,
                           "track index is out of range");
    }
    interchange::track& slot = timeline->tracks[track_index_];
    if (slot.id != edited_.id || slot.kind != edited_.kind ||
        slot.index != edited_.index) {
      return command_error(qcore::errors::kInvalidArgument,
                           "the edited track is not the track at this index");
    }
    prior_ = slot;
    has_prior_ = true;
    std::swap(slot, edited_);
    return result<void>::ok();
  }
  interchange::sequence* timeline = target_->mutable_timeline();
  if (timeline == nullptr || track_index_ >= timeline->tracks.size()) {
    return command_error(errors::kDocNoTimeline,
                         "the document owns no timeline");
  }
  std::swap(timeline->tracks[track_index_], edited_);
  return result<void>::ok();
}

result<void> timeline_edit::undo() {
  if (!has_prior_) {
    return command_error(errors::kDocNothingToUndo,
                         "the command has not been applied");
  }
  interchange::sequence* timeline = target_->mutable_timeline();
  if (timeline == nullptr || track_index_ >= timeline->tracks.size()) {
    return command_error(errors::kDocNoTimeline,
                         "the document owns no timeline");
  }
  std::swap(timeline->tracks[track_index_], edited_);
  return result<void>::ok();
}

}  // namespace qcore::doc
