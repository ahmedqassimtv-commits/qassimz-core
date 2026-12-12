// The nine timeline verbs (timeline_edits.hpp): geometry after each edit, and
// the refusals that keep a caller from getting a plausible-looking wrong answer.

#include <string>

#include <gtest/gtest.h>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/timeline_edits.hpp"

namespace {

using namespace qcore::interchange;

clip_item make_clip(const std::string& id, std::int64_t start, std::int64_t end,
                    std::int64_t in = 0) {
  clip_item clip;
  clip.id = id;
  clip.start_ticks = start;
  clip.end_ticks = end;
  clip.in_ticks = in;
  return clip;
}

track three_clips() {
  track value;
  value.id = "t1";
  value.clips = {make_clip("A", 0, 100), make_clip("B", 100, 200),
                 make_clip("C", 200, 300)};
  return value;
}

const clip_item* clip(const track& value, const std::string& id) {
  for (const clip_item& item : value.clips) {
    if (item.id == id) {
      return &item;
    }
  }
  return nullptr;
}

// The covering invariant every verb must leave true.
void expect_ordered_and_disjoint(const track& value) {
  for (std::size_t i = 1; i < value.clips.size(); ++i) {
    EXPECT_LE(value.clips[i - 1].end_ticks, value.clips[i].start_ticks)
        << "clips " << value.clips[i - 1].id << " and " << value.clips[i].id;
  }
  for (const clip_item& item : value.clips) {
    EXPECT_GT(item.end_ticks, item.start_ticks) << item.id << " is empty";
    EXPECT_GE(item.start_ticks, 0) << item.id;
  }
}

TEST(TimelineEdits, InsertPushesLaterClipsAndSplitsAStraddledOne) {
  const auto edited = insert_clip(three_clips(), make_clip("N", 0, 40), 50);
  ASSERT_TRUE(edited.has_value());
  const track& value = edited.value();
  ASSERT_EQ(value.clips.size(), 5u);
  ASSERT_NE(clip(value, "N"), nullptr);
  EXPECT_EQ(clip(value, "N")->start_ticks, 50);
  EXPECT_EQ(clip(value, "N")->end_ticks, 90);
  // A straddled the insert point, so it was split and its right half moved with
  // everything after it; without that the track would overlap.
  ASSERT_NE(clip(value, "A"), nullptr);
  EXPECT_EQ(clip(value, "A")->end_ticks, 50);
  ASSERT_NE(clip(value, "A.b"), nullptr);
  EXPECT_EQ(clip(value, "A.b")->start_ticks, 90);
  EXPECT_EQ(clip(value, "A.b")->in_ticks, 50);
  EXPECT_EQ(clip(value, "B")->start_ticks, 140);
  EXPECT_EQ(clip(value, "C")->start_ticks, 240);
  expect_ordered_and_disjoint(value);
}

TEST(TimelineEdits, OverwriteSplitsWhatItLandsInAndMovesTheTailMediaOffset) {
  const auto edited = overwrite_clip(three_clips(), make_clip("O", 0, 60), 120);
  ASSERT_TRUE(edited.has_value());
  const track& value = edited.value();
  EXPECT_EQ(clip(value, "B")->end_ticks, 120);
  ASSERT_NE(clip(value, "B.b"), nullptr);
  EXPECT_EQ(clip(value, "B.b")->start_ticks, 180);
  EXPECT_EQ(clip(value, "B.b")->in_ticks, 80);
  expect_ordered_and_disjoint(value);
}

TEST(TimelineEdits, LiftLeavesTheGapAndExtractClosesIt) {
  const auto lifted = lift_clip(three_clips(), "B");
  ASSERT_TRUE(lifted.has_value());
  EXPECT_EQ(lifted.value().clips.size(), 2u);
  EXPECT_EQ(clip(lifted.value(), "C")->start_ticks, 200);

  const auto extracted = extract_clip(three_clips(), "B");
  ASSERT_TRUE(extracted.has_value());
  EXPECT_EQ(clip(extracted.value(), "A")->end_ticks, 100);
  EXPECT_EQ(clip(extracted.value(), "C")->start_ticks, 100);
}

TEST(TimelineEdits, RippleMovesEveryLaterClipByTheSameDelta) {
  const auto edited = ripple_clip(three_clips(), "A", clip_edge::out, 50);
  ASSERT_TRUE(edited.has_value());
  EXPECT_EQ(clip(edited.value(), "A")->end_ticks, 150);
  EXPECT_EQ(clip(edited.value(), "B")->start_ticks, 150);
  EXPECT_EQ(clip(edited.value(), "C")->start_ticks, 250);
  expect_ordered_and_disjoint(edited.value());
}

TEST(TimelineEdits, RippleThatWouldEmptyTheClipIsRefused) {
  const auto edited = ripple_clip(three_clips(), "A", clip_edge::out, -100);
  ASSERT_FALSE(edited.has_value());
  EXPECT_EQ(edited.error().code, errors::kEditEmptyResult);
}

TEST(TimelineEdits, RollMovesTheBoundaryAndNothingElse) {
  const auto edited = roll_clip(three_clips(), "A", 20);
  ASSERT_TRUE(edited.has_value());
  EXPECT_EQ(clip(edited.value(), "A")->end_ticks, 120);
  EXPECT_EQ(clip(edited.value(), "B")->start_ticks, 120);
  EXPECT_EQ(clip(edited.value(), "B")->in_ticks, 20);
  EXPECT_EQ(clip(edited.value(), "C")->start_ticks, 200);
}

TEST(TimelineEdits, RollAtTheLastClipIsRefused) {
  const auto edited = roll_clip(three_clips(), "C", 10);
  ASSERT_FALSE(edited.has_value());
  EXPECT_EQ(edited.error().code, errors::kEditNoBoundary);
}

TEST(TimelineEdits, SlipMovesTheMediaWindowAndNotTheClip) {
  const auto edited = slip_clip(three_clips(), {"A", 10, 1000});
  ASSERT_TRUE(edited.has_value());
  EXPECT_EQ(clip(edited.value(), "A")->in_ticks, 10);
  EXPECT_EQ(clip(edited.value(), "A")->start_ticks, 0);
  EXPECT_EQ(clip(edited.value(), "A")->end_ticks, 100);
}

TEST(TimelineEdits, SlipPastTheMediaHandleIsRefusedNotClamped) {
  const auto edited = slip_clip(three_clips(), {"A", -10, 1000});
  ASSERT_FALSE(edited.has_value());
  EXPECT_EQ(edited.error().code, errors::kEditNoHandle);
}

TEST(TimelineEdits, SlideBorrowsFromBothNeighbours) {
  const auto edited = slide_clip(three_clips(), "B", 10);
  ASSERT_TRUE(edited.has_value());
  EXPECT_EQ(clip(edited.value(), "A")->end_ticks, 110);
  EXPECT_EQ(clip(edited.value(), "B")->start_ticks, 110);
  EXPECT_EQ(clip(edited.value(), "C")->start_ticks, 210);
  EXPECT_EQ(clip(edited.value(), "C")->in_ticks, 10);
  expect_ordered_and_disjoint(edited.value());
}

TEST(TimelineEdits, SlideAtEitherEndIsRefused) {
  const auto first = slide_clip(three_clips(), "A", 10);
  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().code, errors::kEditNoNeighbour);
  const auto last = slide_clip(three_clips(), "C", 10);
  ASSERT_FALSE(last.has_value());
  EXPECT_EQ(last.error().code, errors::kEditNoNeighbour);
}

TEST(TimelineEdits, RazorAtABoundaryIsRefusedRatherThanBeingANoOp) {
  const auto refused = razor_clip(three_clips(), "A", 0, "A2");
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, errors::kEditEmptyResult);
}

TEST(TimelineEdits, RazorSplitsOneClipIntoTwoWithTheInPointAdvanced) {
  const auto edited = razor_clip(three_clips(), "A", 50, "A2");
  ASSERT_TRUE(edited.has_value());
  EXPECT_EQ(clip(edited.value(), "A")->end_ticks, 50);
  ASSERT_NE(clip(edited.value(), "A2"), nullptr);
  EXPECT_EQ(clip(edited.value(), "A2")->start_ticks, 50);
  EXPECT_EQ(clip(edited.value(), "A2")->end_ticks, 100);
  EXPECT_EQ(clip(edited.value(), "A2")->in_ticks, 50);
  expect_ordered_and_disjoint(edited.value());
}

TEST(TimelineEdits, UnknownClipIsRefusedByName) {
  const auto edited = lift_clip(three_clips(), "ZZ");
  ASSERT_FALSE(edited.has_value());
  EXPECT_EQ(edited.error().code, errors::kEditUnknownClip);
}

TEST(TimelineEdits, AnOverlappingTrackIsRefusedRatherThanEdited) {
  track broken = three_clips();
  broken.clips[1].start_ticks = 50;  // overlaps A
  const auto edited = lift_clip(broken, "B");
  ASSERT_FALSE(edited.has_value());
  EXPECT_EQ(edited.error().code, errors::kEditTrackNotOrdered);
}

}  // namespace
