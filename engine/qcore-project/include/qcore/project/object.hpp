// qcore::project::object — objects, both reference styles, and the table that
// resolves them (ORDER 65 item 2, Stage C).
//
// A project file is a flattened object graph, not a tree, and it references an
// object in one of two ways: a numeric ObjectRef, or a 16-byte ObjectURef. One
// object can carry both, and the two indexes cover the same objects, so a
// numeric reference and a GUID reference to one object resolve to the same
// row.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "qcore/project/class_id.hpp"
#include "qcore/project/errors.hpp"
#include "qcore/project/property.hpp"
#include "qcore/result.hpp"

namespace qcore::project {

// A reference to an object, in whichever of the two styles the file used.
struct object_ref {
  enum class kind : std::uint8_t {
    numeric = 0,
    guid = 1,
  };

  kind reference = kind::numeric;
  std::uint32_t number = 0;
  class_id guid{};

  [[nodiscard]] static object_ref numeric_ref(std::uint32_t number);
  [[nodiscard]] static object_ref guid_ref(class_id guid);

  bool operator==(const object_ref& other) const = default;
};

struct object {  // NOLINT(bugprone-exception-escape) -- the implicit default constructor allocates through std::string and std::map, so it can throw; it is treated as noexcept because the MSVC STL marks those constructors noexcept, so a bad_alloc here would terminate, and the pinned 22.1.8 reports exactly that path as it already does at result.hpp:48 (BASE_AUDIT rows 1 and 5)
  // The numeric id the file states; 0 means it stated none.
  std::uint32_t number = 0;
  // The GUID the file states; an all-zero class_id means it stated none.
  class_id guid{};
  // The ClassID of the object's class. Which GUIDs exist is data.
  class_id type{};
  std::string name;
  property_set properties;

  bool operator==(const object& other) const = default;
};

// Objects in insertion order, with a numeric index and a GUID index over the
// same rows. Rows are never removed in this stage, so an index stays valid.
class object_table {
 public:
  using index = std::size_t;

  // Not noexcept, and said so: the implicit default constructor inherits
  // noexcept from the MSVC STL's container constructors, but constructing
  // the unordered_map index can allocate (the pinned clang-tidy traces
  // unordered_map -> _Hash -> _Assign_grow -> allocate), so the inherited
  // noexcept was a claim this type cannot keep. Nothing in the tree
  // requires nothrow default construction of an object_table (no
  // static_assert states it, and result<T> moves derive from the move
  // constructor, which stays noexcept), so the honest declaration replaces
  // the inherited one instead of a suppression. REG-165's two
  // bugprone-exception-escape suppressions (object, property_set) stand;
  // this instance takes the declaration route because the noexcept here
  // was implicit and removable.
  object_table() noexcept(false) = default;

  // Adds an object. Refuses a duplicate numeric id (kInvalidArgument), a
  // duplicate GUID (kInvalidArgument), and an object that carries neither a
  // numeric id nor a GUID, which nothing could ever reference.
  [[nodiscard]] result<index> add(object value);

  // Resolves either reference style to a row. A reference that names no row is
  // refused with kDanglingReference, which is a named error and not a null
  // pointer or a sentinel index.
  [[nodiscard]] result<index> resolve(const object_ref& reference) const;

  [[nodiscard]] const object& at(index position) const;
  // Mutable access for a caller that owns the table and edits a row in place
  // (qcore-doc's commands, ORDER 65 item 3). Rows are never removed in this
  // stage, so an index stays valid; adding a row may move the storage, so a
  // caller holds the index and not a pointer.
  [[nodiscard]] object& at(index position);
  [[nodiscard]] const std::vector<object>& objects() const noexcept;
  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] bool empty() const noexcept;

 private:
  std::vector<object> objects_;
  std::unordered_map<std::uint32_t, index> by_number_;
  std::map<class_id, index> by_guid_;
};

}  // namespace qcore::project
