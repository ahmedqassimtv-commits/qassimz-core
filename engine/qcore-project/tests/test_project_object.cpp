// qcore-project object table tests (ORDER 65 item 2, Stage C).
//
// Two references of different kinds to one object must resolve to one row, and
// a reference that names no row must be a named error rather than a null.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "qcore/error.hpp"
#include "qcore/project/class_id.hpp"
#include "qcore/project/errors.hpp"
#include "qcore/project/object.hpp"

namespace {

using qcore::project::class_id;
using qcore::project::object;
using qcore::project::object_ref;
using qcore::project::object_table;

constexpr const char* kSequenceClass = "6a15d903-8739-11d5-af2d-9b7855ad8974";
constexpr const char* kSequenceUid = "d1f0a2b4-0000-4000-8000-000000000001";

// The four parts of an object, named, so three adjacent string arguments cannot
// be swapped by mistake (bugprone-easily-swappable-parameters).
struct object_spec {
  std::uint32_t number;
  const char* uid;
  const char* type;
  const char* name;
};

object make_object(const object_spec& spec) {
  object value;
  value.number = spec.number;
  const auto uid = class_id::parse(spec.uid);
  const auto type = class_id::parse(spec.type);
  EXPECT_TRUE(uid.has_value());
  EXPECT_TRUE(type.has_value());
  value.guid = uid.value();
  value.type = type.value();
  value.name = spec.name;
  return value;
}

}  // namespace

TEST(ProjectObject, NumericAndGuidReferencesResolveToSameObject) {
  object_table table;
  const auto added = table.add(make_object(object_spec{7, kSequenceUid, kSequenceClass,
                                           "Sequence 01"}));
  ASSERT_TRUE(added.has_value());
  EXPECT_EQ(added.value(), 0U);

  const auto by_number = table.resolve(object_ref::numeric_ref(7));
  ASSERT_TRUE(by_number.has_value());
  const auto by_guid = table.resolve(
      object_ref::guid_ref(class_id::parse(kSequenceUid).value()));
  ASSERT_TRUE(by_guid.has_value());

  // Same row, so the same object behind it.
  EXPECT_EQ(by_number.value(), by_guid.value());
  EXPECT_EQ(table.at(by_number.value()).name, "Sequence 01");
  EXPECT_EQ(table.at(by_guid.value()).name, "Sequence 01");
}

TEST(ProjectObject, DanglingNumericReferenceIsNamed) {
  object_table table;
  ASSERT_TRUE(table.add(make_object(object_spec{1, kSequenceUid, kSequenceClass, "one"}))
                  .has_value());
  const auto missing = table.resolve(object_ref::numeric_ref(99));
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::project::errors::kDanglingReference);
  EXPECT_STREQ(missing.error().category.c_str(),
               qcore::project::errors::kCategory);
  EXPECT_NE(missing.error().message.find("dangling reference"),
            std::string::npos);
  EXPECT_NE(missing.error().message.find("99"), std::string::npos);
}

TEST(ProjectObject, DanglingGuidReferenceIsNamed) {
  object_table table;
  ASSERT_TRUE(table.add(make_object(object_spec{1, kSequenceUid, kSequenceClass, "one"}))
                  .has_value());
  const auto other = class_id::parse("11111111-2222-3333-4444-555555555555");
  ASSERT_TRUE(other.has_value());
  const auto missing = table.resolve(object_ref::guid_ref(other.value()));
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::project::errors::kDanglingReference);
  EXPECT_NE(missing.error().message.find("11111111-2222-3333-4444-555555555555"),
            std::string::npos);

  // An all-zero GUID is a reference to nothing, and is refused the same way.
  const auto zero = table.resolve(object_ref::guid_ref(class_id{}));
  ASSERT_FALSE(zero.has_value());
  EXPECT_EQ(zero.error().code, qcore::project::errors::kDanglingReference);
}

TEST(ProjectObject, RefusesDuplicateNumber) {
  object_table table;
  ASSERT_TRUE(table.add(make_object(object_spec{3, kSequenceUid, kSequenceClass, "first"}))
                  .has_value());
  const auto duplicate = table.add(make_object(object_spec{
      3, "22222222-2222-2222-2222-222222222222", kSequenceClass, "second"}));
  ASSERT_FALSE(duplicate.has_value());
  EXPECT_EQ(duplicate.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(duplicate.error().message.find("duplicate object number"),
            std::string::npos);
  EXPECT_EQ(table.size(), 1U);
}

TEST(ProjectObject, RefusesDuplicateGuid) {
  object_table table;
  ASSERT_TRUE(table.add(make_object(object_spec{4, kSequenceUid, kSequenceClass, "first"}))
                  .has_value());
  const auto duplicate =
      table.add(make_object(object_spec{5, kSequenceUid, kSequenceClass, "second"}));
  ASSERT_FALSE(duplicate.has_value());
  EXPECT_EQ(duplicate.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(duplicate.error().message.find("duplicate object GUID"),
            std::string::npos);
  EXPECT_EQ(table.size(), 1U);
  // The refused object left no trace in either index.
  EXPECT_FALSE(table.resolve(object_ref::numeric_ref(5)).has_value());
}

TEST(ProjectObject, RefusesObjectWithNeitherId) {
  object_table table;
  object nameless;
  nameless.name = "no ids";
  const auto refused = table.add(nameless);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, qcore::errors::kInvalidArgument);
  EXPECT_TRUE(table.empty());
}

TEST(ProjectObject, ObjectsKeepInsertionOrder) {
  object_table table;
  ASSERT_TRUE(table.add(make_object(object_spec{10, kSequenceUid, kSequenceClass, "a"}))
                  .has_value());
  ASSERT_TRUE(table
                  .add(make_object(object_spec{20, "33333333-3333-3333-3333-333333333333",
                                   kSequenceClass, "b"}))
                  .has_value());
  ASSERT_TRUE(table
                  .add(make_object(object_spec{30, "44444444-4444-4444-4444-444444444444",
                                   kSequenceClass, "c"}))
                  .has_value());
  ASSERT_EQ(table.size(), 3U);
  EXPECT_EQ(table.at(0).name, "a");
  EXPECT_EQ(table.at(1).name, "b");
  EXPECT_EQ(table.at(2).name, "c");
  const auto second = table.resolve(object_ref::numeric_ref(20));
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second.value(), 1U);
}

TEST(ProjectObject, ObjectCarriesItsPropertiesAndClass) {
  object_table table;
  object value = make_object(object_spec{8, kSequenceUid, kSequenceClass, "with props"});
  qcore::project::property_def definition;
  definition.id = qcore::project::property_id{5};
  definition.units = "px";
  ASSERT_TRUE(value.properties
                  .insert(definition, qcore::project::property_value::real(1.25))
                  .has_value());
  ASSERT_TRUE(table.add(value).has_value());

  const object& stored = table.at(0);
  EXPECT_EQ(stored.type.to_string(), kSequenceClass);
  EXPECT_EQ(stored.guid.to_string(), kSequenceUid);
  ASSERT_EQ(stored.properties.size(), 1U);
  const auto* held = stored.properties.value_of(qcore::project::property_id{5});
  ASSERT_NE(held, nullptr);
  EXPECT_DOUBLE_EQ(held->as_real(), 1.25);
}
