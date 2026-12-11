// qcore::interchange::evaluator unit, boundary-table, and property tests.
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/interchange/evaluator.hpp"
#include "qcore/interchange/model.hpp"

namespace {

using qcore::interchange::active_clip;
using qcore::interchange::clip_item;
using qcore::interchange::effect_param_ref;
using qcore::interchange::effect_ref;
using qcore::interchange::evaluate_timeline;
using qcore::interchange::rational_rate;
using qcore::interchange::sequence;
using qcore::interchange::track;
using qcore::interchange::track_kind;

constexpr rational_rate kRate24{24, 1};

clip_item make_clip(const char* id, std::int64_t start, std::int64_t end,
                    std::int64_t in_ticks = 0, std::int64_t out_ticks = 0) {
  clip_item clip;
  clip.id = id;
  clip.name = id;
  clip.media_id = "m1";
  clip.start_ticks = start;
  clip.end_ticks = end;
  clip.in_ticks = in_ticks;
  clip.out_ticks = out_ticks;
  return clip;
}

TEST(InterchangeEvaluator, GapReturnsEmptyWithoutActiveClips) {
  sequence seq;
  seq.id = "seq-1";
  seq.duration_ticks = 500;
  track v1;
  v1.id = "trk-v1";
  v1.kind = track_kind::video;
  v1.index = 0;
  v1.clips.push_back(make_clip("c1", 0, 100));
  v1.clips.push_back(make_clip("c2", 200, 300));
  seq.tracks.push_back(v1);

  EXPECT_TRUE(evaluate_timeline(seq, kRate24, 100).empty());
  EXPECT_TRUE(evaluate_timeline(seq, kRate24, 150).empty());
  EXPECT_TRUE(evaluate_timeline(seq, kRate24, 199).empty());
  EXPECT_TRUE(evaluate_timeline(seq, kRate24, 350).empty());
}

TEST(InterchangeEvaluator, ClipSpanningTimeComputesLocalAndSourceTicks) {
  sequence seq;
  seq.duration_ticks = 1000;
  track v1;
  v1.id = "trk-v1";
  v1.clips.push_back(make_clip("c1", 100, 400, 50, 500));
  seq.tracks.push_back(v1);

  const auto res = evaluate_timeline(seq, kRate24, 225);
  ASSERT_EQ(res.size(), 1U);
  EXPECT_EQ(res[0].clip_id, "c1");
  EXPECT_EQ(res[0].track_id, "trk-v1");
  EXPECT_EQ(res[0].local_ticks, 125);
  EXPECT_EQ(res[0].source_ticks, 175);
}

TEST(InterchangeEvaluator, BoundaryTableAtClipStartEndInAndOut) {
  // Clip spans timeline [100, 200), source in=50, out=120 -> trimmed effective
  // active timeline range is [100, 170) because at t=170 source_ticks == 120.
  sequence seq;
  seq.duration_ticks = 500;
  track v1;
  v1.id = "trk-v1";
  v1.clips.push_back(make_clip("c-trimmed", 100, 200, 50, 120));
  // Second clip abutting at [200, 300) with no explicit out_ticks (out=0).
  v1.clips.push_back(make_clip("c-full", 200, 300, 10, 0));
  seq.tracks.push_back(v1);

  struct boundary_case {
    std::int64_t t;
    bool expect_active;
    const char* expect_id;
    std::int64_t expect_local;
    std::int64_t expect_source;
  };

  constexpr std::array<boundary_case, 10> kCases{{
      {99, false, "", 0, 0},
      {100, true, "c-trimmed", 0, 50},
      {101, true, "c-trimmed", 1, 51},
      {169, true, "c-trimmed", 69, 119},
      {170, false, "", 0, 0},
      {199, false, "", 0, 0},
      {200, true, "c-full", 0, 10},
      {299, true, "c-full", 99, 109},
      {300, false, "", 0, 0},
      {301, false, "", 0, 0},
  }};

  for (const auto& tc : kCases) {
    const auto res = evaluate_timeline(seq, kRate24, tc.t);
    if (!tc.expect_active) {
      EXPECT_TRUE(res.empty()) << "Expected gap at t=" << tc.t;
    } else {
      ASSERT_EQ(res.size(), 1U) << "Expected 1 active clip at t=" << tc.t;
      EXPECT_EQ(res[0].clip_id, tc.expect_id);
      EXPECT_EQ(res[0].local_ticks, tc.expect_local);
      EXPECT_EQ(res[0].source_ticks, tc.expect_source);
    }
  }
}

TEST(InterchangeEvaluator, ZeroAndNegativeLengthClipsAreSkippedDeterministically) {
  sequence seq;
  seq.duration_ticks = 500;
  track v1;
  v1.id = "trk-v1";
  v1.clips.push_back(make_clip("zero-len", 100, 100, 0, 0));
  v1.clips.push_back(make_clip("neg-len", 200, 100, 0, 0));
  v1.clips.push_back(make_clip("neg-in", 50, 250, -10, 100));
  v1.clips.push_back(make_clip("zero-trim", 50, 250, 40, 40));
  v1.clips.push_back(make_clip("neg-trim", 50, 250, 40, 20));
  v1.clips.push_back(make_clip("valid", 50, 250, 10, 300));
  seq.tracks.push_back(v1);

  const auto res = evaluate_timeline(seq, kRate24, 100);
  ASSERT_EQ(res.size(), 1U);
  EXPECT_EQ(res[0].clip_id, "valid");
  EXPECT_EQ(res[0].local_ticks, 50);
  EXPECT_EQ(res[0].source_ticks, 60);
}

TEST(InterchangeEvaluator, OverlappingClipsOnSameTrackReturnInStableTrackOrder) {
  sequence seq;
  seq.duration_ticks = 500;
  track v1;
  v1.id = "trk-v1";
  v1.clips.push_back(make_clip("first", 0, 300, 0, 0));
  v1.clips.push_back(make_clip("second", 100, 400, 25, 0));
  v1.clips.push_back(make_clip("third", 150, 250, 5, 0));
  seq.tracks.push_back(v1);

  const auto res = evaluate_timeline(seq, kRate24, 175);
  ASSERT_EQ(res.size(), 3U);
  EXPECT_EQ(res[0].clip_id, "first");
  EXPECT_EQ(res[0].local_ticks, 175);
  EXPECT_EQ(res[0].source_ticks, 175);
  EXPECT_EQ(res[1].clip_id, "second");
  EXPECT_EQ(res[1].local_ticks, 75);
  EXPECT_EQ(res[1].source_ticks, 100);
  EXPECT_EQ(res[2].clip_id, "third");
  EXPECT_EQ(res[2].local_ticks, 25);
  EXPECT_EQ(res[2].source_ticks, 30);
}

TEST(InterchangeEvaluator, MultiTrackEvaluationPreservesTrackAndClipOrder) {
  sequence seq;
  seq.duration_ticks = 400;

  track v1;
  v1.id = "v1";
  v1.kind = track_kind::video;
  v1.index = 0;
  v1.clips.push_back(make_clip("v1-c1", 0, 300));

  track v2;
  v2.id = "v2";
  v2.kind = track_kind::video;
  v2.index = 1;
  v2.clips.push_back(make_clip("v2-c1", 50, 250));

  track a1;
  a1.id = "a1";
  a1.kind = track_kind::audio;
  a1.index = 0;
  a1.clips.push_back(make_clip("a1-c1", 0, 400));

  seq.tracks.push_back(v1);
  seq.tracks.push_back(v2);
  seq.tracks.push_back(a1);

  const auto res = evaluate_timeline(seq, kRate24, 100);
  ASSERT_EQ(res.size(), 3U);
  EXPECT_EQ(res[0].clip_id, "v1-c1");
  EXPECT_EQ(res[0].track_id, "v1");
  EXPECT_EQ(res[1].clip_id, "v2-c1");
  EXPECT_EQ(res[1].track_id, "v2");
  EXPECT_EQ(res[2].clip_id, "a1-c1");
  EXPECT_EQ(res[2].track_id, "a1");
  EXPECT_EQ(res[2].kind, track_kind::audio);
}

TEST(InterchangeEvaluator, TimeBeforeTimelineStartAndAfterEndReturnsEmpty) {
  sequence seq;
  seq.duration_ticks = 200;
  track v1;
  v1.id = "trk-v1";
  v1.clips.push_back(make_clip("c1", 0, 300));
  seq.tracks.push_back(v1);

  EXPECT_TRUE(evaluate_timeline(seq, kRate24, -1).empty());
  EXPECT_TRUE(evaluate_timeline(seq, kRate24, -1000).empty());
  EXPECT_EQ(evaluate_timeline(seq, kRate24, 199).size(), 1U);
  EXPECT_TRUE(evaluate_timeline(seq, kRate24, 200).empty());
  EXPECT_TRUE(evaluate_timeline(seq, kRate24, 250).empty());
}

TEST(InterchangeEvaluator, InvalidTickRateOrNegativeDurationReturnsEmpty) {
  sequence seq;
  seq.duration_ticks = 200;
  track v1;
  v1.id = "trk-v1";
  v1.clips.push_back(make_clip("c1", 0, 200));
  seq.tracks.push_back(v1);

  EXPECT_TRUE(evaluate_timeline(seq, rational_rate{0, 1}, 50).empty());
  EXPECT_TRUE(evaluate_timeline(seq, rational_rate{24, 0}, 50).empty());
  EXPECT_TRUE(evaluate_timeline(seq, rational_rate{-24, 1}, 50).empty());

  seq.duration_ticks = -5;
  EXPECT_TRUE(evaluate_timeline(seq, kRate24, 50).empty());
}

TEST(InterchangeEvaluator, ActiveClipCarriesOrderedEffectsView) {
  sequence seq;
  seq.duration_ticks = 300;
  track v1;
  v1.id = "trk-v1";
  clip_item clip = make_clip("c1", 0, 300);
  effect_ref fx1;
  fx1.id = "fx-blur";
  fx1.name = "Gaussian Blur";
  fx1.enabled = true;
  fx1.numeric_params.push_back(effect_param_ref{"radius", 4.5});
  effect_ref fx2;
  fx2.id = "fx-color";
  fx2.name = "Color Balance";
  fx2.enabled = false;
  clip.effects.push_back(fx1);
  clip.effects.push_back(fx2);
  v1.clips.push_back(clip);
  seq.tracks.push_back(v1);

  const auto res = evaluate_timeline(seq, kRate24, 42);
  ASSERT_EQ(res.size(), 1U);
  ASSERT_EQ(res[0].effects.size(), 2U);
  EXPECT_EQ(res[0].effects[0].id, "fx-blur");
  EXPECT_TRUE(res[0].effects[0].enabled);
  EXPECT_EQ(res[0].effects[1].id, "fx-color");
  EXPECT_FALSE(res[0].effects[1].enabled);
  // View borrows directly from the model with no copy allocation.
  EXPECT_EQ(res[0].effects.data(), seq.tracks[0].clips[0].effects.data());
}

TEST(InterchangeEvaluator, TrackIdAndKindAndIndexArePreserved) {
  sequence seq;
  seq.duration_ticks = 100;
  track a2;
  a2.id = "audio-track-2";
  a2.kind = track_kind::audio;
  a2.index = 2;
  a2.clips.push_back(make_clip("clip-a", 10, 90));
  seq.tracks.push_back(a2);

  const auto res = evaluate_timeline(seq, kRate24, 20);
  ASSERT_EQ(res.size(), 1U);
  EXPECT_EQ(res[0].track_id, "audio-track-2");
  EXPECT_EQ(res[0].kind, track_kind::audio);
  EXPECT_EQ(res[0].track_index, 2U);
}

TEST(InterchangeEvaluator, PropertyDeterministicAcrossRepeatedQueries) {
  sequence seq;
  seq.duration_ticks = 200;
  track v1;
  v1.id = "v1";
  v1.clips.push_back(make_clip("c1", 0, 120, 10, 100));
  v1.clips.push_back(make_clip("c2", 60, 180, 0, 0));
  track a1;
  a1.id = "a1";
  a1.kind = track_kind::audio;
  a1.clips.push_back(make_clip("a1-c1", 20, 200, 5, 0));
  seq.tracks.push_back(v1);
  seq.tracks.push_back(a1);

  for (std::int64_t t = -10; t <= 210; t += 7) {
    const auto first = evaluate_timeline(seq, kRate24, t);
    const auto second = evaluate_timeline(seq, kRate24, t);
    EXPECT_EQ(first, second) << "Non-deterministic result at t=" << t;
  }
}

TEST(InterchangeEvaluator, PropertySingleClipLocalTimeAdvancesMonotonically) {
  sequence seq;
  seq.duration_ticks = 500;
  track v1;
  v1.id = "v1";
  constexpr std::int64_t kStart = 50;
  constexpr std::int64_t kEnd = 250;
  constexpr std::int64_t kIn = 30;
  v1.clips.push_back(make_clip("mono", kStart, kEnd, kIn, 0));
  seq.tracks.push_back(v1);

  std::int64_t prev_local = -1;
  std::int64_t prev_source = -1;
  for (std::int64_t t = kStart; t < kEnd; t += 5) {
    const auto res = evaluate_timeline(seq, kRate24, t);
    ASSERT_EQ(res.size(), 1U);
    EXPECT_GT(res[0].local_ticks, prev_local);
    EXPECT_GT(res[0].source_ticks, prev_source);
    EXPECT_EQ(res[0].local_ticks, t - kStart);
    EXPECT_EQ(res[0].source_ticks, kIn + res[0].local_ticks);
    prev_local = res[0].local_ticks;
    prev_source = res[0].source_ticks;
  }
}

}  // namespace
