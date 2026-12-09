// qcore::project object table implementation (ORDER 65 item 2, Stage C).
#include "qcore/project/object.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "qcore/verify.hpp"
#include "detail/error_util.hpp"

namespace qcore::project {

object_ref object_ref::numeric_ref(std::uint32_t number) {
  object_ref reference;
  reference.reference = kind::numeric;
  reference.number = number;
  return reference;
}

object_ref object_ref::guid_ref(class_id guid) {
  object_ref reference;
  reference.reference = kind::guid;
  reference.guid = guid;
  return reference;
}

result<object_table::index> object_table::add(object value) {
  if (value.number == 0 && value.guid.is_zero()) {
    return result<index>::err(detail::project_error(
        errors::kInvalidArgument,
        "object has neither a numeric id nor a GUID, so nothing could "
        "reference it"));
  }
  if (value.number != 0 &&
      by_number_.find(value.number) != by_number_.end()) {
    return result<index>::err(detail::project_error(
        errors::kInvalidArgument,
        "duplicate object number: " + std::to_string(value.number) +
            " is already in this table"));
  }
  if (!value.guid.is_zero() && by_guid_.find(value.guid) != by_guid_.end()) {
    return result<index>::err(detail::project_error(
        errors::kInvalidArgument,
        "duplicate object GUID: " + value.guid.to_string() +
            " is already in this table"));
  }
  const index position = objects_.size();
  if (value.number != 0) {
    by_number_.emplace(value.number, position);
  }
  if (!value.guid.is_zero()) {
    by_guid_.emplace(value.guid, position);
  }
  objects_.push_back(std::move(value));
  return result<index>::ok(position);
}

result<object_table::index> object_table::resolve(
    const object_ref& reference) const {
  if (reference.reference == object_ref::kind::numeric) {
    const auto found = by_number_.find(reference.number);
    if (found == by_number_.end()) {
      return result<index>::err(detail::project_error(
          errors::kDanglingReference,
          "dangling reference: numeric id " +
              std::to_string(reference.number) +
              " names no object in this table (" +
              std::to_string(objects_.size()) + " objects)"));
    }
    return result<index>::ok(found->second);
  }
  const auto found = by_guid_.find(reference.guid);
  if (found == by_guid_.end()) {
    return result<index>::err(detail::project_error(
        errors::kDanglingReference,
        "dangling reference: GUID " + reference.guid.to_string() +
            " names no object in this table (" +
            std::to_string(objects_.size()) + " objects)"));
  }
  return result<index>::ok(found->second);
}

const object& object_table::at(index position) const {
  QCORE_VERIFY(position < objects_.size());
  return objects_[position];
}

object& object_table::at(index position) {
  QCORE_VERIFY(position < objects_.size());
  return objects_[position];
}

const std::vector<object>& object_table::objects() const noexcept {
  return objects_;
}

std::size_t object_table::size() const noexcept {
  return objects_.size();
}

bool object_table::empty() const noexcept {
  return objects_.empty();
}

}  // namespace qcore::project
