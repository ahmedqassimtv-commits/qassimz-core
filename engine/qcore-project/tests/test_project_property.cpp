// qcore-project property model tests (ORDER 65 item 2, Stage C).
//
// The set tests build the same set twice inside one process and compare the
// two, rather than asserting what the container is documented to do: the
// property under test is that two builds of one set agree, which is what a
// reader and a writer rely on.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/project/errors.hpp"
#include "qcore/project/property.hpp"

namespace {

using qcore::project::blob_value;
using qcore::project::colour4;
using qcore::project::point2;
using qcore::project::property_def;
using qcore::project::property_id;
using qcore::project::property_set;
using qcore::project::property_value;
using qcore::project::value_kind;

property_def definition_for(std::uint32_t id) {
  property_def definition;
  definition.id = property_id{id};
  definition.control = 3;
  definition.units = "px";
  definition.bounds.lower = -100.0;
  definition.bounds.upper = 100.0;
  definition.bounds.has_lower = true;
  definition.bounds.has_upper = true;
  definition.time_varying = true;
  return definition;
}

// The ids of a set in iteration order.
std::vector<std::uint32_t> id_sequence(const property_set& set) {
  std::vector<std::uint32_t> ids;
  for (const auto& item : set.entries()) {
    ids.push_back(item.first.value);
  }
  return ids;
}

}  // namespace

TEST(ProjectProperty, EveryValueKindRoundTrips) {
  // none, and then one of each kind, each read back through its own accessor.
  const property_value none;
  EXPECT_EQ(none.kind(), value_kind::none);
  EXPECT_TRUE(none.is_none());

  const property_value boolean = property_value::boolean(true);
  EXPECT_EQ(boolean.kind(), value_kind::boolean);
  EXPECT_TRUE(boolean.as_boolean());

  const property_value integer = property_value::integer(-9007199254740993LL);
  EXPECT_EQ(integer.kind(), value_kind::integer);
  EXPECT_EQ(integer.as_integer(), -9007199254740993LL);

  const property_value real = property_value::real(29.97);
  EXPECT_EQ(real.kind(), value_kind::real);
  EXPECT_DOUBLE_EQ(real.as_real(), 29.97);

  const property_value text = property_value::text("Lumetri");
  EXPECT_EQ(text.kind(), value_kind::text);
  EXPECT_EQ(text.as_text(), "Lumetri");

  const property_value point = property_value::point(point2{1.5, -2.5});
  EXPECT_EQ(point.kind(), value_kind::point);
  EXPECT_DOUBLE_EQ(point.as_point().x, 1.5);
  EXPECT_DOUBLE_EQ(point.as_point().y, -2.5);

  const property_value colour = property_value::colour(colour4{0.1, 0.2, 0.3, 1.0});
  EXPECT_EQ(colour.kind(), value_kind::colour);
  EXPECT_DOUBLE_EQ(colour.as_colour().b, 0.3);

  blob_value raw;
  raw.bytes = {std::uint8_t{1}, std::uint8_t{2}, std::uint8_t{3}};
  raw.hash = "abc";
  const property_value blob = property_value::blob(raw);
  EXPECT_EQ(blob.kind(), value_kind::blob);
  EXPECT_EQ(blob.as_blob().bytes.size(), 3U);

  // A copy keeps the kind and the value; assigning over it changes both, which
  // is also what makes this copy a working one rather than a spare reference.
  property_value copied = integer;
  EXPECT_TRUE(copied == integer);
  EXPECT_EQ(copied.kind(), value_kind::integer);
  copied = text;
  EXPECT_EQ(copied.kind(), value_kind::text);
  EXPECT_EQ(copied.as_text(), "Lumetri");
  EXPECT_FALSE(copied == integer);
}

TEST(ProjectProperty, BlobKeepsBytesAndHash) {
  // The bytes are the file's bytes and the hash is the file's hash, kept
  // verbatim: nothing here recomputes or decodes either.
  blob_value value;
  value.bytes = {std::uint8_t{0xDE}, std::uint8_t{0xAD}, std::uint8_t{0xBE},
                 std::uint8_t{0xEF}, std::uint8_t{0x00}};
  value.hash = "a3f5c9d1";
  const property_value held = property_value::blob(value);

  EXPECT_EQ(held.as_blob().bytes, value.bytes);
  EXPECT_EQ(held.as_blob().hash, "a3f5c9d1");
  EXPECT_EQ(held.as_blob().bytes.size(), 5U);
  EXPECT_EQ(held.as_blob().bytes[3], 0xEFU);
  EXPECT_EQ(held.as_blob().bytes[4], 0x00U);
}

TEST(ProjectProperty, SetRefusesDuplicatePropertyId) {
  property_set set;
  ASSERT_TRUE(set.insert(definition_for(42), property_value::real(1.0))
                  .has_value());
  const auto second = set.insert(definition_for(42), property_value::real(2.0));
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code, qcore::errors::kInvalidArgument);
  EXPECT_STREQ(second.error().category.c_str(),
               qcore::project::errors::kCategory);
  EXPECT_NE(second.error().message.find("duplicate property id"),
            std::string::npos);
  // The first value is untouched.
  ASSERT_EQ(set.size(), 1U);
  const property_value* kept = set.value_of(property_id{42});
  ASSERT_NE(kept, nullptr);
  EXPECT_DOUBLE_EQ(kept->as_real(), 1.0);
}

TEST(ProjectProperty, SetIterationOrderIsIdenticalAcrossTwoBuilds) {
  // The same four properties, inserted in two different orders.
  const std::uint32_t forwards[] = {1, 3, 5, 7};
  const std::uint32_t backwards[] = {7, 5, 3, 1};
  property_set first;
  for (const std::uint32_t id : forwards) {
    ASSERT_TRUE(
        first.insert(definition_for(id), property_value::integer(id)).has_value());
  }
  property_set second;
  for (const std::uint32_t id : backwards) {
    ASSERT_TRUE(second.insert(definition_for(id), property_value::integer(id))
                    .has_value());
  }
  const std::vector<std::uint32_t> expected{1, 3, 5, 7};
  EXPECT_EQ(id_sequence(first), expected);
  EXPECT_EQ(id_sequence(second), expected);
  // And the two sets are equal as values, not merely similar.
  EXPECT_TRUE(first == second);
}

TEST(ProjectProperty, SetAssignRefusesUnknownId) {
  property_set set;
  ASSERT_TRUE(set.insert(definition_for(1), property_value::real(0.0))
                  .has_value());
  const auto assigned = set.assign(property_id{2}, property_value::real(1.0));
  ASSERT_FALSE(assigned.has_value());
  EXPECT_EQ(assigned.error().code, qcore::errors::kNotFound);
  EXPECT_NE(assigned.error().message.find("unknown property id"),
            std::string::npos);
  EXPECT_EQ(set.size(), 1U);
}

TEST(ProjectProperty, SetAssignReplacesTheValue) {
  property_set set;
  ASSERT_TRUE(set.insert(definition_for(9), property_value::real(0.5))
                  .has_value());
  ASSERT_TRUE(set.assign(property_id{9}, property_value::real(2.5)).has_value());
  ASSERT_EQ(set.size(), 1U);
  const property_value* value = set.value_of(property_id{9});
  ASSERT_NE(value, nullptr);
  EXPECT_DOUBLE_EQ(value->as_real(), 2.5);
  // The definition is not replaced with the value.
  const property_set::entry* found = set.find(property_id{9});
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->definition.units, "px");
}

TEST(ProjectProperty, DefinitionKeepsControlBoundsUnitsAndTimeVarying) {
  property_set set;
  property_def definition = definition_for(11);
  definition.time_varying = true;
  ASSERT_TRUE(set.insert(definition, property_value::real(3.0)).has_value());

  const property_set::entry* found = set.find(property_id{11});
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->definition.control, 3U);
  EXPECT_EQ(found->definition.units, "px");
  EXPECT_DOUBLE_EQ(found->definition.bounds.lower, -100.0);
  EXPECT_DOUBLE_EQ(found->definition.bounds.upper, 100.0);
  EXPECT_TRUE(found->definition.bounds.has_lower);
  EXPECT_TRUE(found->definition.bounds.has_upper);
  EXPECT_TRUE(found->definition.time_varying);

  // A property the set does not hold is a null from find and value_of, which
  // is how a caller distinguishes "absent" from "present with kind none".
  EXPECT_EQ(set.find(property_id{12}), nullptr);
  EXPECT_EQ(set.value_of(property_id{12}), nullptr);
}
