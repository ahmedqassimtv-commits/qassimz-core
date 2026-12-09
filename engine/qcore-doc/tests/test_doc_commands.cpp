// ORDER 65 item 3: the four commands over the qcore-project model, and the
// stack contract they must honour (command.hpp).
//
// Every assertion below is a value read back from the document, or a stack
// depth read from count(): the merge behaviour is asserted by depth, not by
// inspecting a command.

#include <cstddef>
#include <cstdint>
#include <memory>

#include "gtest/gtest.h"

#include "qcore/doc/commands.hpp"
#include "qcore/doc/errors.hpp"
#include "qcore/doc/document.hpp"
#include "qcore/doc/stack.hpp"
#include "qcore/project/keyframe.hpp"
#include "qcore/project/object.hpp"
#include "qcore/project/property.hpp"
#include "qcore/verify.hpp"

namespace {

using qcore::doc::add_keyframe;
using qcore::doc::document;
using qcore::doc::move_clip;
using qcore::doc::remove_keyframe;
using qcore::doc::set_property;
using qcore::doc::undo_stack;
namespace project = qcore::project;

// A clip object: a start position in integer ticks, and an opacity that is a
// real, so a test can show a non-integer property being refused as a position.
constexpr project::property_id kStart{1};
constexpr project::property_id kOpacity{2};

// One clip's identity and its start tick, named rather than passed as two
// adjacent integers.
struct clip_spec {
  std::uint32_t number;
  std::int64_t start_ticks;
};

[[nodiscard]] project::object make_clip(clip_spec spec) {
  project::object value;
  value.number = spec.number;
  auto start = value.properties.insert(
      project::property_def{kStart, 6, {}, "", false},
      project::property_value::integer(spec.start_ticks));
  EXPECT_TRUE(start.has_value());
  auto opacity = value.properties.insert(
      project::property_def{kOpacity, 4, {}, "px", false},
      project::property_value::real(1.0));
  EXPECT_TRUE(opacity.has_value());
  return value;
}

// Two clips with the same shape, so a test can compare a document against a
// freshly built one instead of against remembered values.
void fill(document& doc) {
  const auto first = doc.add(make_clip(clip_spec{10, 5000}));
  const auto second = doc.add(make_clip(clip_spec{11, 9000}));
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
}

[[nodiscard]] project::object_ref numeric(std::uint32_t number) {
  return project::object_ref::numeric_ref(number);
}

[[nodiscard]] const project::property_value& value_at(
    const document& doc, document::index row, project::property_id id) {
  const project::property_value* found = doc.at(row).properties.value_of(id);
  QCORE_VERIFY(found != nullptr);
  return *found;
}

[[nodiscard]] project::keyframe key(std::int64_t ticks, double value,
                                    project::interpolation mode) {
  return project::keyframe{ticks, project::property_value::real(value), mode};
}

}  // namespace

TEST(DocCommands, SetPropertyUndoRestoresTheExactPriorValue) {
  document doc;
  fill(doc);
  undo_stack stack;

  auto pushed = stack.push(std::make_unique<set_property>(
      doc, numeric(10), kOpacity, project::property_value::real(0.25)));
  ASSERT_TRUE(pushed.has_value());
  EXPECT_DOUBLE_EQ(value_at(doc, 0, kOpacity).as_real(), 0.25);
  EXPECT_EQ(stack.count(), std::size_t{1});

  ASSERT_TRUE(stack.undo().has_value());
  EXPECT_DOUBLE_EQ(value_at(doc, 0, kOpacity).as_real(), 1.0);
  EXPECT_EQ(stack.index(), std::size_t{0});

  ASSERT_TRUE(stack.redo().has_value());
  EXPECT_DOUBLE_EQ(value_at(doc, 0, kOpacity).as_real(), 0.25);
}

TEST(DocCommands, SetPropertyRefusesADanglingReferenceAndLeavesTheDocument) {
  document doc;
  fill(doc);
  document expected;
  fill(expected);
  undo_stack stack;

  auto pushed = stack.push(std::make_unique<set_property>(
      doc, numeric(999), kOpacity, project::property_value::real(0.5)));
  ASSERT_FALSE(pushed.has_value());
  EXPECT_EQ(pushed.error().code, project::errors::kDanglingReference);
  EXPECT_EQ(pushed.error().category, "qcore.project");
  EXPECT_EQ(stack.count(), std::size_t{0});
  EXPECT_EQ(doc, expected);
}

TEST(DocCommands, SetPropertyRefusesAPropertyTheSetDoesNotHold) {
  document doc;
  fill(doc);
  document expected;
  fill(expected);
  undo_stack stack;

  auto pushed = stack.push(std::make_unique<set_property>(
      doc, numeric(10), project::property_id{77},
      project::property_value::real(0.5)));
  ASSERT_FALSE(pushed.has_value());
  EXPECT_EQ(pushed.error().code, project::errors::kUnknownProperty);
  EXPECT_EQ(stack.count(), std::size_t{0});
  EXPECT_EQ(doc, expected);
}

TEST(DocCommands, SetPropertyMergesADragIntoOneUndoStepByDepth) {
  document doc;
  fill(doc);
  undo_stack stack;

  for (int step = 1; step <= 5; ++step) {
    auto pushed = stack.push(std::make_unique<set_property>(
        doc, numeric(10), kOpacity,
        project::property_value::real(static_cast<double>(step) / 10.0)));
    ASSERT_TRUE(pushed.has_value());
  }
  // Five pushes, one history entry: that is the drag being one undo step.
  EXPECT_EQ(stack.count(), std::size_t{1});
  EXPECT_DOUBLE_EQ(value_at(doc, 0, kOpacity).as_real(), 0.5);

  ASSERT_TRUE(stack.undo().has_value());
  EXPECT_EQ(stack.count(), std::size_t{1});
  EXPECT_DOUBLE_EQ(value_at(doc, 0, kOpacity).as_real(), 1.0);

  // Redo of a merged command reapplies the group's last value, not its first.
  ASSERT_TRUE(stack.redo().has_value());
  EXPECT_DOUBLE_EQ(value_at(doc, 0, kOpacity).as_real(), 0.5);
}

TEST(DocCommands, SetPropertyOnDifferentPropertiesDoesNotMerge) {
  document doc;
  fill(doc);
  undo_stack stack;

  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(10), kOpacity,
                      project::property_value::real(0.2)))
                  .has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(10), kStart,
                      project::property_value::integer(7000)))
                  .has_value());
  EXPECT_EQ(stack.count(), std::size_t{2});
}

TEST(DocCommands, SetPropertyOnDifferentObjectsDoesNotMerge) {
  document doc;
  fill(doc);
  undo_stack stack;

  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(10), kOpacity,
                      project::property_value::real(0.2)))
                  .has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(11), kOpacity,
                      project::property_value::real(0.2)))
                  .has_value());
  EXPECT_EQ(stack.count(), std::size_t{2});
}

TEST(DocCommands, ACommandPushedAfterAnUndoStartsAFreshMergeGroup) {
  document doc;
  fill(doc);
  undo_stack stack;

  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(10), kOpacity,
                      project::property_value::real(0.2)))
                  .has_value());
  ASSERT_TRUE(stack.undo().has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(10), kOpacity,
                      project::property_value::real(0.4)))
                  .has_value());

  // The new group's undo returns to the value before it, not to the value the
  // discarded command had written.
  ASSERT_TRUE(stack.undo().has_value());
  EXPECT_DOUBLE_EQ(value_at(doc, 0, kOpacity).as_real(), 1.0);
}

TEST(DocCommands, AddKeyframeCreatesTheTrackAndUndoLeavesTheDocumentExactly) {
  document doc;
  fill(doc);
  document expected;
  fill(expected);
  undo_stack stack;

  ASSERT_TRUE(stack
                  .push(std::make_unique<add_keyframe>(
                      doc, numeric(10), kOpacity,
                      key(1000, 0.5, project::interpolation::linear)))
                  .has_value());
  const project::keyframe_track* track = doc.find_track(0, kOpacity);
  ASSERT_NE(track, nullptr);
  EXPECT_EQ(track->size(), std::size_t{1});

  ASSERT_TRUE(stack.undo().has_value());
  // Not just "no keyframes": the track the command created is gone, so the
  // document equals the one built before the push.
  EXPECT_EQ(doc.find_track(0, kOpacity), nullptr);
  EXPECT_EQ(doc, expected);
}

TEST(DocCommands, AddKeyframeRefusesADuplicatePositionAndLeavesTheTrack) {
  document doc;
  fill(doc);
  undo_stack stack;

  ASSERT_TRUE(stack
                  .push(std::make_unique<add_keyframe>(
                      doc, numeric(10), kOpacity,
                      key(1000, 0.5, project::interpolation::linear)))
                  .has_value());
  auto refused = stack.push(std::make_unique<add_keyframe>(
      doc, numeric(10), kOpacity,
      key(1000, 0.9, project::interpolation::hold)));
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, project::errors::kInvalidArgument);
  EXPECT_EQ(stack.count(), std::size_t{1});
  const project::keyframe_track* track = doc.find_track(0, kOpacity);
  ASSERT_NE(track, nullptr);
  ASSERT_EQ(track->size(), std::size_t{1});
  EXPECT_DOUBLE_EQ(track->keys()[0].value.as_real(), 0.5);
}

TEST(DocCommands, AddKeyframeOutOfOrderLandsInTickOrder) {
  document doc;
  fill(doc);
  undo_stack stack;

  ASSERT_TRUE(stack
                  .push(std::make_unique<add_keyframe>(
                      doc, numeric(10), kOpacity,
                      key(2000, 0.9, project::interpolation::linear)))
                  .has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<add_keyframe>(
                      doc, numeric(10), kOpacity,
                      key(1000, 0.5, project::interpolation::linear)))
                  .has_value());
  const project::keyframe_track* track = doc.find_track(0, kOpacity);
  ASSERT_NE(track, nullptr);
  ASSERT_EQ(track->size(), std::size_t{2});
  EXPECT_EQ(track->keys()[0].ticks, 1000);
  EXPECT_EQ(track->keys()[1].ticks, 2000);
}

TEST(DocCommands, RemoveKeyframeUndoRestoresTheValueAndTheMode) {
  document doc;
  fill(doc);
  undo_stack stack;

  ASSERT_TRUE(stack
                  .push(std::make_unique<add_keyframe>(
                      doc, numeric(10), kOpacity,
                      key(1000, 0.5, project::interpolation::linear)))
                  .has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<add_keyframe>(
                      doc, numeric(10), kOpacity,
                      key(2000, 0.9, project::interpolation::smooth)))
                  .has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<remove_keyframe>(doc, numeric(10),
                                                          kOpacity, 2000))
                  .has_value());
  const project::keyframe_track* after_remove = doc.find_track(0, kOpacity);
  ASSERT_NE(after_remove, nullptr);
  EXPECT_EQ(after_remove->size(), std::size_t{1});

  ASSERT_TRUE(stack.undo().has_value());
  const project::keyframe_track* restored = doc.find_track(0, kOpacity);
  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->size(), std::size_t{2});
  const project::keyframe* back = restored->at(2000);
  ASSERT_NE(back, nullptr);
  EXPECT_DOUBLE_EQ(back->value.as_real(), 0.9);
  EXPECT_EQ(back->mode, project::interpolation::smooth);
}

TEST(DocCommands, RemoveKeyframeRefusesAPositionTheTrackDoesNotHold) {
  document doc;
  fill(doc);
  document expected;
  fill(expected);
  undo_stack stack;

  auto refused = stack.push(std::make_unique<remove_keyframe>(
      doc, numeric(10), kOpacity, 1234));
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, qcore::doc::errors::kDocNoKeyframeAtPosition);
  EXPECT_EQ(stack.count(), std::size_t{0});
  EXPECT_EQ(doc, expected);
}

TEST(DocCommands, MoveClipMergesADragIntoOneUndoStepByDepth) {
  document doc;
  fill(doc);
  undo_stack stack;

  for (std::int64_t step = 1; step <= 5; ++step) {
    auto pushed = stack.push(std::make_unique<move_clip>(
        doc, numeric(10), kStart, 5000 + (step * 100)));
  }
  EXPECT_EQ(stack.count(), std::size_t{1});
  EXPECT_EQ(value_at(doc, 0, kStart).as_integer(), 5500);

  ASSERT_TRUE(stack.undo().has_value());
  EXPECT_EQ(value_at(doc, 0, kStart).as_integer(), 5000);
  ASSERT_TRUE(stack.redo().has_value());
  EXPECT_EQ(value_at(doc, 0, kStart).as_integer(), 5500);
}

TEST(DocCommands, MoveClipRefusesAPropertyThatIsNotAnIntegerTick) {
  document doc;
  fill(doc);
  document expected;
  fill(expected);
  undo_stack stack;

  auto refused =
      stack.push(std::make_unique<move_clip>(doc, numeric(10), kOpacity, 4000));
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(stack.count(), std::size_t{0});
  EXPECT_EQ(doc, expected);
}

TEST(DocCommands, MoveClipAndSetPropertyOnOnePropertyDoNotMerge) {
  document doc;
  fill(doc);
  undo_stack stack;

  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(10), kStart,
                      project::property_value::integer(6000)))
                  .has_value());
  ASSERT_TRUE(
      stack.push(std::make_unique<move_clip>(doc, numeric(10), kStart, 6500))
          .has_value());
  EXPECT_EQ(stack.count(), std::size_t{2});
}

TEST(DocCommands, AMacroOfThreePropertySetsUndoesAsOneStep) {
  document doc;
  fill(doc);
  document expected;
  fill(expected);
  undo_stack stack;

  ASSERT_TRUE(stack.begin_macro().has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(10), kOpacity,
                      project::property_value::real(0.2)))
                  .has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(11), kOpacity,
                      project::property_value::real(0.3)))
                  .has_value());
  ASSERT_TRUE(stack
                  .push(std::make_unique<set_property>(
                      doc, numeric(11), kStart,
                      project::property_value::integer(12000)))
                  .has_value());
  ASSERT_TRUE(stack.end_macro().has_value());
  EXPECT_EQ(stack.count(), std::size_t{1});

  ASSERT_TRUE(stack.undo().has_value());
  EXPECT_EQ(doc, expected);
  EXPECT_EQ(stack.index(), std::size_t{0});

  ASSERT_TRUE(stack.redo().has_value());
  EXPECT_DOUBLE_EQ(value_at(doc, 0, kOpacity).as_real(), 0.2);
  EXPECT_DOUBLE_EQ(value_at(doc, 1, kOpacity).as_real(), 0.3);
  EXPECT_EQ(value_at(doc, 1, kStart).as_integer(), 12000);
}
