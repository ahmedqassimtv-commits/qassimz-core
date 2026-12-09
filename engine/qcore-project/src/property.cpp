// qcore::project property values and sets (ORDER 65 item 2, Stage C).
#include "qcore/project/property.hpp"

#include <cstdint>
#include <string>
#include <utility>

#include "qcore/verify.hpp"
#include "detail/error_util.hpp"

namespace qcore::project {
namespace {

// Alternative indexes of the storage variant, in the order the type declares
// them. Kept next to kind() so the two cannot drift apart silently.
constexpr std::size_t kIndexNone = 0;
constexpr std::size_t kIndexBoolean = 1;
constexpr std::size_t kIndexInteger = 2;
constexpr std::size_t kIndexReal = 3;
constexpr std::size_t kIndexText = 4;
constexpr std::size_t kIndexPoint = 5;
constexpr std::size_t kIndexColour = 6;
constexpr std::size_t kIndexBlob = 7;

}  // namespace

property_value::property_value(storage_type storage)
    : storage_(std::move(storage)) {}

property_value property_value::boolean(bool value) {
  return property_value(storage_type(value));
}

property_value property_value::integer(std::int64_t value) {
  return property_value(storage_type(value));
}

property_value property_value::real(double value) {
  return property_value(storage_type(value));
}

property_value property_value::text(std::string value) {
  return property_value(storage_type(std::move(value)));
}

property_value property_value::point(point2 value) {
  return property_value(storage_type(value));
}

property_value property_value::colour(colour4 value) {
  return property_value(storage_type(value));
}

property_value property_value::blob(blob_value value) {
  return property_value(storage_type(std::move(value)));
}

value_kind property_value::kind() const noexcept {
  switch (storage_.index()) {
    case kIndexBoolean:
      return value_kind::boolean;
    case kIndexInteger:
      return value_kind::integer;
    case kIndexReal:
      return value_kind::real;
    case kIndexText:
      return value_kind::text;
    case kIndexPoint:
      return value_kind::point;
    case kIndexColour:
      return value_kind::colour;
    case kIndexBlob:
      return value_kind::blob;
    default:
      return value_kind::none;
  }
}

bool property_value::is_none() const noexcept {
  return storage_.index() == kIndexNone;
}

bool property_value::as_boolean() const {
  QCORE_VERIFY(storage_.index() == kIndexBoolean);
  return std::get<kIndexBoolean>(storage_);
}

std::int64_t property_value::as_integer() const {
  QCORE_VERIFY(storage_.index() == kIndexInteger);
  return std::get<kIndexInteger>(storage_);
}

double property_value::as_real() const {
  QCORE_VERIFY(storage_.index() == kIndexReal);
  return std::get<kIndexReal>(storage_);
}

const std::string& property_value::as_text() const {
  QCORE_VERIFY(storage_.index() == kIndexText);
  return std::get<kIndexText>(storage_);
}

point2 property_value::as_point() const {
  QCORE_VERIFY(storage_.index() == kIndexPoint);
  return std::get<kIndexPoint>(storage_);
}

colour4 property_value::as_colour() const {
  QCORE_VERIFY(storage_.index() == kIndexColour);
  return std::get<kIndexColour>(storage_);
}

const blob_value& property_value::as_blob() const {
  QCORE_VERIFY(storage_.index() == kIndexBlob);
  return std::get<kIndexBlob>(storage_);
}

result<void> property_set::insert(property_def definition,
                                 property_value value) {
  const std::uint32_t id = definition.id.value;
  const auto inserted = entries_.try_emplace(
      property_id{id}, entry{std::move(definition), std::move(value)});
  if (!inserted.second) {
    return result<void>::err(detail::project_error(
        errors::kInvalidArgument,
        "duplicate property id: " + std::to_string(id) +
            " is already in this set"));
  }
  return result<void>::ok();
}

result<void> property_set::assign(property_id id, property_value value) {
  const auto found = entries_.find(id);
  if (found == entries_.end()) {
    return result<void>::err(detail::project_error(
        errors::kUnknownProperty,
        "unknown property id: " + std::to_string(id.value) +
            " is not in this set"));
  }
  found->second.value = std::move(value);
  return result<void>::ok();
}

const property_set::entry* property_set::find(property_id id) const {
  const auto found = entries_.find(id);
  return found == entries_.end() ? nullptr : &found->second;
}

const property_value* property_set::value_of(property_id id) const {
  const entry* found = find(id);
  return found == nullptr ? nullptr : &found->value;
}

const std::map<property_id, property_set::entry>& property_set::entries()
    const noexcept {
  return entries_;
}

std::size_t property_set::size() const noexcept {
  return entries_.size();
}

bool property_set::empty() const noexcept {
  return entries_.empty();
}

}  // namespace qcore::project
