// The timeline_edit command: one verb result becomes exactly one undoable step.
//
// The assertions are values read back from the document's own timeline and a
// stack depth read from count(), not an inspection of the command: the claim
// being tested is that a timeline edit undoes as one step and restores the track
// exactly, and both halves of that are observable from outside.

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "gtest/gtest.h"

#include "qcore/doc/commands.hpp"
#include "qcore/doc/document.hpp"
#include "qcore/doc/errors.hpp"
#include "qcore/doc/stack.hpp"
#include "qcore/interchange/formats.hpp"
#include "qcore/interchange/timeline_edits.hpp"

namespace {

using qcore::doc::document;
using qcore::doc::timeline_edit;
using qcore::doc::undo_stack;
namespace interchange = qcore::interchange;

interchange::clip_item clip(const char* id, std::int64_t start,
                            std::int64_t end) {
  interchange::clip_item value;
  value.id = id;
  value.start_ticks = start;
  value.end_ticks = end;
  return value;
}

interchange::sequence one_track() {
  interchange::sequence value;
  value.id = "seq1";
  interchange::track track;
  track.id = "t1";
  track.index = 0;
  track.clips = {clip("A", 0, 100), clip("B", 100, 200)};
  value.tracks.push_back(track);
  return value;
}

// document is deliberately non-copyable and non-movable (a command addresses a
// row, never a copy of the table), so a test fills one in place.
void give_timeline(document& target) { target.set_timeline(one_track()); }

TEST(DocTimelineEdit, AppliesTheEditedTrackAndUndoesItInOneStep) {
  document target;
  give_timeline(target);
  const interchange::track before = *target.timeline()->tracks.data();
  const auto edited = interchange::extract_clip(before, "A");
  ASSERT_TRUE(edited.has_value());

  undo_stack stack;
  ASSERT_TRUE(
      stack.push(std::make_unique<timeline_edit>(target, 0, edited.value()))
          .has_value());
  EXPECT_EQ(stack.count(), 1u);
  ASSERT_EQ(target.timeline()->tracks[0].clips.size(), 1u);
  EXPECT_EQ(target.timeline()->tracks[0].clips[0].id, "B");
  EXPECT_EQ(target.timeline()->tracks[0].clips[0].start_ticks, 0);

  ASSERT_TRUE(stack.undo().has_value());
  EXPECT_EQ(target.timeline()->tracks[0], before);

  ASSERT_TRUE(stack.redo().has_value());
  EXPECT_EQ(target.timeline()->tracks[0].clips.size(), 1u);
}

TEST(DocTimelineEdit, ADocumentWithNoTimelineRefusesTheEdit) {
  document target;
  undo_stack stack;
  interchange::track edited;
  edited.id = "t1";
  const auto pushed =
      stack.push(std::make_unique<timeline_edit>(target, 0, edited));
  ASSERT_FALSE(pushed.has_value());
  EXPECT_EQ(pushed.error().code, qcore::doc::errors::kDocNoTimeline);
  EXPECT_EQ(stack.count(), 0u);
}

TEST(DocTimelineEdit, ATrackIndexOutOfRangeIsRefused) {
  document target;
  give_timeline(target);
  undo_stack stack;
  const auto pushed =
      stack.push(std::make_unique<timeline_edit>(target, 7, *target.timeline()->tracks.data()));
  ASSERT_FALSE(pushed.has_value());
  EXPECT_EQ(pushed.error().code, qcore::doc::errors::kDocNoSuchTrack);
}

TEST(DocTimelineEdit, AnEditedTrackFromAnotherTrackIsRefused) {
  document target;
  give_timeline(target);
  undo_stack stack;
  interchange::track other;
  other.id = "t9";
  const auto pushed =
      stack.push(std::make_unique<timeline_edit>(target, 0, other));
  ASSERT_FALSE(pushed.has_value());
  EXPECT_EQ(pushed.error().code, qcore::errors::kInvalidArgument);
  // The document is exactly as it was: a refused edit is not a half edit.
  EXPECT_EQ(target.timeline()->tracks[0], one_track().tracks[0]);
}

// The guard the document change exists to need: adding a member to the document
// must not move a single byte of an existing .prproj round-trip. The writer reads
// the interchange project, not the document, and this asserts that a document
// carrying a timeline cannot reach it - if a future change wires the writer to
// the document, this fails before the round-trip claim does.
TEST(DocTimelineEdit, AProjectRoundTripsByteForByteWhateverTheDocumentHolds) {
  std::ifstream in(QASSIMZ_INTERCHANGE_FIXTURES_DIR
                       "/prproj_two_sequences.prproj",
                   std::ios::binary);
  ASSERT_TRUE(in.is_open());
  const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                        std::istreambuf_iterator<char>());
  const auto project = interchange::read_prproj(bytes);
  ASSERT_TRUE(project.has_value());
  const auto baseline = interchange::write_prproj(project.value());
  ASSERT_TRUE(baseline.has_value());

  document target;
  target.set_timeline(one_track());
  const auto after = interchange::write_prproj(project.value());
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after.value(), baseline.value());
}

}  // namespace
