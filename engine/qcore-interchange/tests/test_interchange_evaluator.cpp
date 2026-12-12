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

struct clip_spec {
  const char* id = "";
  std::int64_t start = 0;
  std::int64_t end = 0;
  std::int64_t in_ticks = 0;
  std::int64_t out_ticks = 0;
};

clip_item make_clip(const clip_spec& spec) {
  clip_item clip;
  clip.id = spec.id;
  clip.name = spec.id;
  clip.media_id = "m1";
  clip.start_ticks = spec.start;
  clip.end_ticks = spec.end;
  clip.in_ticks = spec.in_ticks;
  clip.out_ticks = spec.out_ticks;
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
  v1.clips.push_back(make_clip({.id = "c1", .start = 0, .end = 100}));
  v1.clips.push_back(make_clip({.id = "c2", .start = 200, .end = 300}));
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
  v1.clips.push_back(make_clip(
      {.id = "c1", .start = 100, .end = 400, .in_ticks = 50, .out_ticks = 500}));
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
  v1.clips.push_back(make_clip({.id = "c-trimmed",
                                .start = 100,
                                .end = 200,
                                .in_ticks = 50,
                                .out_ticks = 120}));
  // Second clip abutting at [200, 300) with no explicit out_ticks (out=0).
  v1.clips.push_back(
      make_clip({.id = "c-full", .start = 200, .end = 300, .in_ticks = 10}));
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
  v1.clips.push_back(make_clip({.id = "zero-len", .start = 100, .end = 100}));
  v1.clips.push_back(make_clip({.id = "neg-len", .start = 200, .end = 100}));
  v1.clips.push_back(make_clip({.id = "neg-in",
                                .start = 50,
                                .end = 250,
                                .in_ticks = -10,
                                .out_ticks = 100}));
  v1.clips.push_back(make_clip({.id = "zero-trim",
                                .start = 50,
                                .end = 250,
                                .in_ticks = 40,
                                .out_ticks = 40}));
  v1.clips.push_back(make_clip({.id = "neg-trim",
                                .start = 50,
                                .end = 250,
                                .in_ticks = 40,
                                .out_ticks = 20}));
  v1.clips.push_back(make_clip({.id = "valid",
                                .start = 50,
                                .end = 250,
                                .in_ticks = 10,
                                .out_ticks = 300}));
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
  v1.clips.push_back(make_clip({.id = "first", .start = 0, .end = 300}));
  v1.clips.push_back(
      make_clip({.id = "second", .start = 100, .end = 400, .in_ticks = 25}));
  v1.clips.push_back(
      make_clip({.id = "third", .start = 150, .end = 250, .in_ticks = 5}));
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
  v1.clips.push_back(make_clip({.id = "v1-c1", .start = 0, .end = 300}));

  track v2;
  v2.id = "v2";
  v2.kind = track_kind::video;
  v2.index = 1;
  v2.clips.push_back(make_clip({.id = "v2-c1", .start = 50, .end = 250}));

  track a1;
  a1.id = "a1";
  a1.kind = track_kind::audio;
  a1.index = 0;
  a1.clips.push_back(make_clip({.id = "a1-c1", .start = 0, .end = 400}));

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
  v1.clips.push_back(make_clip({.id = "c1", .start = 0, .end = 300}));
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
  v1.clips.push_back(make_clip({.id = "c1", .start = 0, .end = 200}));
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
  clip_item clip = make_clip({.id = "c1", .start = 0, .end = 300});
  effect_ref fx1;
  fx1.id = "fx-blur";
  fx1.name = "Gaussian Blur";
  fx1.enabled = true;
  fx1.numeric_params.push_back(
      effect_param_ref{"radius", 4.5, std::string{}});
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
  a2.clips.push_back(make_clip({.id = "clip-a", .start = 10, .end = 90}));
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
  v1.clips.push_back(make_clip(
      {.id = "c1", .start = 0, .end = 120, .in_ticks = 10, .out_ticks = 100}));
  v1.clips.push_back(make_clip({.id = "c2", .start = 60, .end = 180}));
  track a1;
  a1.id = "a1";
  a1.kind = track_kind::audio;
  a1.clips.push_back(
      make_clip({.id = "a1-c1", .start = 20, .end = 200, .in_ticks = 5}));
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
  v1.clips.push_back(
      make_clip({.id = "mono", .start = kStart, .end = kEnd, .in_ticks = kIn}));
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
