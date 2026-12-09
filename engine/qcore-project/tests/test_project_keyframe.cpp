// qcore-project keyframe track tests (ORDER 65 item 2, Stage C).
//
// Positions are ticks. 24 frames at 24 fps is exactly 254,016,000,000 ticks
// (one second), and one frame is 10,584,000,000 ticks.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "qcore/error.hpp"
#include "qcore/media/time.hpp"
#include "qcore/project/errors.hpp"
#include "qcore/project/keyframe.hpp"
#include "qcore/project/property.hpp"

namespace {

using qcore::project::interpolation;
using qcore::project::keyframe;
using qcore::project::keyframe_track;
using qcore::project::property_value;

// A position wrapper, so the two arguments of a keyframe cannot be swapped by
// mistake (bugprone-easily-swappable-parameters).
struct frame_position {
  std::int64_t ticks;
};

// A keyframe whose value is its own position as a real; tests that need another
// value set it on the returned keyframe.
keyframe at(frame_position position) {
  keyframe frame;
  frame.ticks = position.ticks;
  frame.value = property_value::real(static_cast<double>(position.ticks));
  frame.mode = interpolation::linear;
  return frame;
}

}  // namespace

TEST(ProjectKeyframe, InsertOutOfOrderLandsInOrder) {
  keyframe_track track;
  // Inserted 100, 0, 50, 25; read back 0, 25, 50, 100.
  const std::int64_t insertion_order[] = {100, 0, 50, 25};
  for (const std::int64_t ticks : insertion_order) {
    ASSERT_TRUE(track.insert(at(frame_position{ticks})).has_value()) << ticks;
  }
  const std::int64_t expected[] = {0, 25, 50, 100};
  ASSERT_EQ(track.size(), 4U);
  std::size_t index = 0;
  for (const keyframe& frame : track.keys()) {
    EXPECT_EQ(frame.ticks, expected[index]) << "position " << index;
    EXPECT_DOUBLE_EQ(frame.value.as_real(), static_cast<double>(expected[index]));
    ++index;
  }
  EXPECT_EQ(index, 4U);
}

TEST(ProjectKeyframe, RefusesDuplicatePosition) {
  keyframe_track track;
  ASSERT_TRUE(track.insert(at(frame_position{500})).has_value());
  keyframe duplicate_key = at(frame_position{500});
  duplicate_key.value = property_value::real(2.0);
  const auto duplicate = track.insert(duplicate_key);
  ASSERT_FALSE(duplicate.has_value());
  EXPECT_EQ(duplicate.error().code, qcore::errors::kInvalidArgument);
  EXPECT_STREQ(duplicate.error().category.c_str(),
               qcore::project::errors::kCategory);
  EXPECT_NE(duplicate.error().message.find("duplicate keyframe position"),
            std::string::npos);
  // The first keyframe keeps its value and the track keeps one entry.
  ASSERT_EQ(track.size(), 1U);
  ASSERT_NE(track.at(500), nullptr);
  EXPECT_DOUBLE_EQ(track.at(500)->value.as_real(), 500.0);
}

TEST(ProjectKeyframe, RemoveLeavesTheExactRemainingSet) {
  keyframe_track track;
  for (const std::int64_t ticks : {10, 20, 30}) {
    ASSERT_TRUE(track.insert(at(frame_position{ticks})).has_value());
  }
  EXPECT_TRUE(track.remove(20));
  EXPECT_FALSE(track.remove(20));
  ASSERT_EQ(track.size(), 2U);
  EXPECT_EQ(track.keys()[0].ticks, 10);
  EXPECT_EQ(track.keys()[1].ticks, 30);
  EXPECT_EQ(track.at(20), nullptr);
}

TEST(ProjectKeyframe, AtFindsByPositionAndNullOtherwise) {
  keyframe_track track;
  keyframe frame = at(frame_position{700});
  frame.value = property_value::real(0.25);
  frame.mode = interpolation::hold;
  ASSERT_TRUE(track.insert(frame).has_value());

  const keyframe* found = track.at(700);
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->ticks, 700);
  EXPECT_DOUBLE_EQ(found->value.as_real(), 0.25);
  EXPECT_TRUE(found->mode == interpolation::hold);
  EXPECT_EQ(track.at(701), nullptr);
  EXPECT_FALSE(track.empty());
}

TEST(ProjectKeyframe, PositionOfFramesUsesTheMediaTick) {
  // 24 frames at 24/1 is one second: 24 * 10,584,000,000 = 254,016,000,000.
  const auto one_second =
      keyframe_track::position_of_frames(24, qcore::media::rational_rate{24, 1});
  ASSERT_TRUE(one_second.has_value());
  EXPECT_EQ(one_second.value(), 254016000000LL);
  EXPECT_EQ(one_second.value(), qcore::media::kTicksPerSecond);

  // 1001 frames at 30000/1001 is 1001 * 8,475,667,200 ticks.
  const auto ntsc = keyframe_track::position_of_frames(
      1001, qcore::media::rational_rate{30000, 1001});
  ASSERT_TRUE(ntsc.has_value());
  EXPECT_EQ(ntsc.value(), 1001LL * 8475667200LL);

  // A rate with a zero term is refused by the one time base, not re-derived
  // here.
  const auto refused = keyframe_track::position_of_frames(
      1, qcore::media::rational_rate{24, 0});
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, qcore::errors::kInvalidArgument);
}
