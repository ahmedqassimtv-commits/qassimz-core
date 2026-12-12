#include "qcore/doc/document.hpp"

#include <cstddef>
#include <utility>

#include "qcore/doc/errors.hpp"

namespace qcore::doc {

const interchange::sequence* document::timeline() const noexcept {
  return timeline_ ? &*timeline_ : nullptr;
}

interchange::sequence* document::mutable_timeline() noexcept {
  return timeline_ ? &*timeline_ : nullptr;
}

void document::set_timeline(interchange::sequence value) {
  timeline_ = std::move(value);
}

void document::clear_timeline() noexcept {
  timeline_.reset();
}

result<document::index> document::add(project::object value) {
  return objects_.add(std::move(value));
}

std::size_t document::size() const noexcept {
  return objects_.size();
}

bool document::empty() const noexcept {
  return objects_.empty();
}

const project::object_table& document::objects() const noexcept {
  return objects_;
}

const project::object& document::at(index position) const {
  return objects_.at(position);
}

result<document::index> document::resolve(
    const project::object_ref& reference) const {
  return objects_.resolve(reference);
}

result<project::property_set*> document::properties(index position) {
  if (position >= objects_.size()) {
    return result<project::property_set*>::err(
        qcore::make_error(qcore::errors::kInvalidArgument,
                          "object row out of range", errors::kCategory));
  }
  return result<project::property_set*>::ok(
      &objects_.at(position).properties);
}

const project::keyframe_track* document::find_track(
    index position, project::property_id id) const {
  const auto found = tracks_.find(track_key{position, id});
  if (found == tracks_.end()) {
    return nullptr;
  }
  return &found->second;
}

project::keyframe_track* document::mutable_track(index position,
                                                project::property_id id) {
  const auto found = tracks_.find(track_key{position, id});
  if (found == tracks_.end()) {
    return nullptr;
  }
  return &found->second;
}

result<project::keyframe_track*> document::track_or_create(
    index position, project::property_id id) {
  if (position >= objects_.size()) {
    return result<project::keyframe_track*>::err(
        qcore::make_error(qcore::errors::kInvalidArgument,
                          "object row out of range", errors::kCategory));
  }
  // std::map nodes are stable, so a track pointer survives later inserts.
  return result<project::keyframe_track*>::ok(
      &tracks_[track_key{position, id}]);
}

void document::drop_track_if_empty(index position, project::property_id id) {
  const auto found = tracks_.find(track_key{position, id});
  if (found != tracks_.end() && found->second.empty()) {
    tracks_.erase(found);
  }
}

int document::merge_token(std::uint32_t kind, index position,
                          project::property_id id) {
  const token_key key{kind, position, id};
  const auto found = merge_tokens_.find(key);
  if (found != merge_tokens_.end()) {
    return found->second;
  }
  const int token = next_merge_token_;
  merge_tokens_.emplace(key, token);
  ++next_merge_token_;
  return token;
}

bool document::operator==(const document& other) const {
  return objects_.objects() == other.objects_.objects() &&
         tracks_ == other.tracks_ && timeline_ == other.timeline_;
}

bool document::operator!=(const document& other) const {
  return !(*this == other);
}

}  // namespace qcore::doc
