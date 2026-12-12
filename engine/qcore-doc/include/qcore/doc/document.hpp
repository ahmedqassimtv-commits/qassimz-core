#pragma once

// qcore::doc::document -- the model a command mutates (ORDER 65 item 3,
// Stage D).
//
// A document is one object table (qcore-project) plus the keyframe tracks of
// the properties that are time-varying, keyed by the object's row and the
// property id. A command addresses a row by index and never keeps a pointer
// into the table: adding an object may move the table's storage, and a command
// holding a pointer across that would be a dangling pointer the stack cannot
// see.
//
// No file I/O, no JSON, no UI. The document is in memory; item 4's reader is
// what fills it from a project file.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <tuple>
#include <utility>

#include "qcore/interchange/model.hpp"
#include "qcore/project/keyframe.hpp"
#include "qcore/project/object.hpp"
#include "qcore/project/property.hpp"
#include "qcore/result.hpp"

namespace qcore::doc {

class document {
public:
  using index = project::object_table::index;

  document() = default;
  ~document() = default;

  document(const document&) = delete;
  document& operator=(const document&) = delete;
  document(document&&) = delete;
  document& operator=(document&&) = delete;

  // Adds an object; the object table's own rules apply (a duplicate numeric id
  // or GUID, or an object with neither, is refused with kInvalidArgument).
  [[nodiscard]] result<index> add(project::object value);

  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] bool empty() const noexcept;
  [[nodiscard]] const project::object_table& objects() const noexcept;
  [[nodiscard]] const project::object& at(index position) const;
  [[nodiscard]] result<index> resolve(
      const project::object_ref& reference) const;

  // Mutable access for commands. A row out of range is refused rather than
  // aborting, so a command's failure stays a return value.
  [[nodiscard]] result<project::property_set*> properties(index position);

  // The track for a property, or nullptr when the property is not time-varying.
  [[nodiscard]] const project::keyframe_track* find_track(
      index position, project::property_id id) const;
  [[nodiscard]] project::keyframe_track* mutable_track(
      index position, project::property_id id);
  // The same, created empty when the property has no track yet: this is how a
  // property becomes time-varying.
  [[nodiscard]] result<project::keyframe_track*> track_or_create(
      index position, project::property_id id);

  // Drops a track that holds no keyframes. An undo that created the track uses
  // this so the document is exactly what it was before, not a document with an
  // empty track in it.
  void drop_track_if_empty(index position, project::property_id id);

  // A nonzero, stable token for one merge target: two commands get the same
  // token only when they name the same kind, row and property. That is what
  // lets the stack decide a merge from merge_id() alone, without a cast.
  [[nodiscard]] int merge_token(std::uint32_t kind, index position,
                                project::property_id id);

  // The timeline this document owns, when it has one. Empty until a project
  // reader or a caller fills it, and a document that never grew one is exactly
  // the document this class was before the member existed - which is what keeps
  // the .prproj writer byte-identical for a project no timeline was built from.
  // The timeline is a value here, not a pointer: the commands that edit it swap
  // one value for another, and that swap is what makes each of them exactly one
  // undoable step.
  [[nodiscard]] const interchange::sequence* timeline() const noexcept;
  [[nodiscard]] interchange::sequence* mutable_timeline() noexcept;
  void set_timeline(interchange::sequence value);
  void clear_timeline() noexcept;

  // Model state only: the objects and their tracks. Merge tokens are
  // bookkeeping and are not part of it.
  bool operator==(const document& other) const;
  bool operator!=(const document& other) const;

private:
  using track_key = std::pair<index, project::property_id>;
  using token_key = std::tuple<std::uint32_t, index, project::property_id>;

  project::object_table objects_;
  std::map<track_key, project::keyframe_track> tracks_;
  std::map<token_key, int> merge_tokens_;
  int next_merge_token_ = 1;
  std::optional<interchange::sequence> timeline_;
};

}  // namespace qcore::doc
