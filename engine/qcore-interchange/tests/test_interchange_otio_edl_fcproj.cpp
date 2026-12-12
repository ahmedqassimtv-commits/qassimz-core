// Tests for OTIO JSON, EDL CMX 3600, and .fcproj readers/writers.
#include <gtest/gtest.h>

#include <string>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/formats.hpp"
#include "qcore/interchange/model.hpp"

namespace {

using namespace qcore::interchange;

TEST(InterchangeOtioEdlFcproj, OtioWriteAndReadRoundTripAndDroppedSchemaReport) {
  timeline_project src;
  src.name = "OTIO Reel";
  src.media.push_back(media_ref{
      .id = "m1",
      .name = "Shot01.exr",
      .path = "file:///media/Shot01.exr",
      .duration_ticks = frames_to_ticks(240, rational_rate{24, 1}).value(),
  });
  sequence seq;
  seq.id = "s1";
  seq.name = "OTIO Reel";
  seq.fps = rational_rate{24, 1};
  track v1;
  v1.kind = track_kind::video;
  v1.index = 0;
  v1.name = "V1";
  v1.clips.push_back(clip_item{
      .id = "c1",
      .name = "Shot 01",
      .media_id = "m1",
      .start_ticks = frames_to_ticks(24, seq.fps).value(),  // 1s leading gap
      .end_ticks = frames_to_ticks(96, seq.fps).value(),
      .in_ticks = frames_to_ticks(10, seq.fps).value(),
      .out_ticks = frames_to_ticks(82, seq.fps).value(),
      .effects = {},
      .color_preset_json = {},
  });
  seq.tracks.push_back(std::move(v1));
  seq.markers.push_back(marker{
      .name = "Grade Note",
      .position_ticks = frames_to_ticks(48, seq.fps).value(),
      .duration_ticks = frames_to_ticks(12, seq.fps).value(),
      .comment = "Warm highlights",
  });
  src.sequences.push_back(std::move(seq));

  const auto json = write_otio(src);
  ASSERT_TRUE(json.has_value()) << json.error().message;

  const auto parsed = read_otio(json.value());
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  ASSERT_EQ(parsed.value().sequences.size(), 1U);
  ASSERT_EQ(parsed.value().sequences[0].tracks.size(), 1U);
  ASSERT_EQ(parsed.value().sequences[0].tracks[0].clips.size(), 1U);
  const clip_item& c = parsed.value().sequences[0].tracks[0].clips[0];
  EXPECT_EQ(c.name, "Shot 01");
  EXPECT_EQ(c.start_ticks, frames_to_ticks(24, rational_rate{24, 1}).value());
  EXPECT_EQ(c.end_ticks, frames_to_ticks(96, rational_rate{24, 1}).value());
  EXPECT_EQ(c.in_ticks, frames_to_ticks(10, rational_rate{24, 1}).value());
  ASSERT_EQ(parsed.value().sequences[0].markers.size(), 1U);
  EXPECT_EQ(parsed.value().sequences[0].markers[0].name, "Grade Note");

  // Unsupported nested Stack schema inside Track must be reported in dropped.
  const std::string with_unknown = R"({
    "OTIO_SCHEMA": "Timeline.1",
    "name": "Drop Check",
    "tracks": {
      "OTIO_SCHEMA": "Stack.1",
      "children": [{
        "OTIO_SCHEMA": "Track.1",
        "kind": "Video",
        "children": [{
          "OTIO_SCHEMA": "Stack.1",
          "name": "Nested Comp"
        }]
      }]
    }
  })";
  const auto dropped_res = read_otio(with_unknown);
  ASSERT_TRUE(dropped_res.has_value()) << dropped_res.error().message;
  ASSERT_EQ(dropped_res.value().report.dropped.size(), 1U);
  EXPECT_EQ(dropped_res.value().report.dropped[0].kind,
            "otio_unsupported_schema");
}

TEST(InterchangeOtioEdlFcproj, EdlCmx3600RoundTripAndSpeedLineDropReport) {
  timeline_project src;
  sequence seq;
  seq.name = "CONFORM 01";
  seq.fps = rational_rate{24, 1};
  track v1;
  v1.kind = track_kind::video;
  v1.name = "V1";
  v1.clips.push_back(clip_item{
      .id = "e1",
      .name = "SCENE_01_TAKE_02.MOV",
      .media_id = "A001",
      .start_ticks = frames_to_ticks(0, seq.fps).value(),
      .end_ticks = frames_to_ticks(48, seq.fps).value(),
      .in_ticks = frames_to_ticks(24, seq.fps).value(),
      .out_ticks = frames_to_ticks(72, seq.fps).value(),
      .effects = {},
      .color_preset_json = {},
  });
  seq.tracks.push_back(std::move(v1));
  src.sequences.push_back(std::move(seq));

  const auto edl_text = write_edl(src);
  ASSERT_TRUE(edl_text.has_value()) << edl_text.error().message;

  const auto parsed = read_edl(edl_text.value(), rational_rate{24, 1});
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  ASSERT_EQ(parsed.value().sequences.size(), 1U);
  EXPECT_EQ(parsed.value().sequences[0].name, "CONFORM 01");
  ASSERT_EQ(parsed.value().sequences[0].tracks.size(), 1U);
  ASSERT_EQ(parsed.value().sequences[0].tracks[0].clips.size(), 1U);
  const clip_item& clip = parsed.value().sequences[0].tracks[0].clips[0];
  EXPECT_EQ(clip.name, "SCENE_01_TAKE_02.MOV");
  EXPECT_EQ(clip.in_ticks, frames_to_ticks(24, rational_rate{24, 1}).value());
  EXPECT_EQ(clip.end_ticks, frames_to_ticks(48, rational_rate{24, 1}).value());

  // Dissolve + M2 speed change line
  const std::string edl_with_m2 =
      "TITLE: SPEED TEST\n"
      "FCM: NON-DROP FRAME\n"
      "001  A001  V  D  012  00:00:01:00 00:00:03:00 00:00:00:00 00:00:02:00\n"
      "M2   A001      048.0                00:00:01:00\n";
  const auto m2_res = read_edl(edl_with_m2, rational_rate{24, 1});
  ASSERT_TRUE(m2_res.has_value()) << m2_res.error().message;
  ASSERT_EQ(m2_res.value().sequences[0].tracks[0].transitions.size(), 1U);
  EXPECT_EQ(m2_res.value().sequences[0].tracks[0].transitions[0].duration_ticks,
            frames_to_ticks(12, rational_rate{24, 1}).value());
  ASSERT_EQ(m2_res.value().report.dropped.size(), 1U);
  EXPECT_EQ(m2_res.value().report.dropped[0].kind, "edl_speed_change");
}

TEST(InterchangeOtioEdlFcproj, FcprojReadsV1AndRefusesNewerSchemaVersion) {
  const std::string fcproj_v1 = R"({
    "format": "filmcraft.project",
    "schema_version": 1,
    "name": "Short Film",
    "bins": [{"id": "b1", "name": "Dailies", "item_ids": ["m1"]}],
    "media": [{"id": "m1", "name": "CamA.mov", "path": "/media/CamA.mov", "duration_ticks": 2540160000000}],
    "luts": ["/luts/kodak2383.cube"],
    "sequences": [{
      "id": "s1",
      "name": "Edit 1",
      "fps": {"num": 24, "den": 1},
      "tracks": [{
        "kind": "video",
        "name": "V1",
        "items": [{
          "id": "i1",
          "name": "Hero Shot",
          "media_id": "m1",
          "start_ticks": 0,
          "end_ticks": 508032000000,
          "in_ticks": 0,
          "out_ticks": 508032000000,
          "effects": [
            {"id": "exposure", "enabled": true, "params": {"ev": 0.5}},
            {"id": "custom_third_party_blur", "enabled": true, "params": {"radius": 8.0}}
          ]
        }]
      }],
      "markers": [{"name": "Cut", "position_ticks": 254016000000, "duration_ticks": 0, "comment": "Tighten"}]
    }]
  })";

  const auto res = read_fcproj(fcproj_v1);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const timeline_project& proj = res.value();
  EXPECT_EQ(proj.source_format, "fcproj");
  EXPECT_EQ(proj.bins.size(), 1U);
  EXPECT_EQ(proj.media.size(), 1U);
  EXPECT_EQ(proj.lut_paths.size(), 1U);
  ASSERT_EQ(proj.sequences.size(), 1U);
  ASSERT_EQ(proj.sequences[0].tracks[0].clips[0].effects.size(), 1U);
  EXPECT_EQ(proj.sequences[0].tracks[0].clips[0].effects[0].id, "exposure");
  ASSERT_EQ(proj.report.dropped.size(), 1U);
  EXPECT_EQ(proj.report.dropped[0].kind, "fcproj_unmapped_effect");

  // Newer schema version must be refused loudly.
  const std::string fcproj_v99 = R"({
    "format": "filmcraft.project",
    "schema_version": 99,
    "name": "Future Project"
  })";
  const auto bad = read_fcproj(fcproj_v99);
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error().code, errors::kUnsupportedVersion);
}

}  // namespace
