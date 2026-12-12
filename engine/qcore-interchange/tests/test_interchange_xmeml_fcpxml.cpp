// Tests for XMEML (v4/v5) reader/writer and FCPXML (1.9-1.11) reader.
#include <gtest/gtest.h>

#include <string>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/formats.hpp"
#include "qcore/interchange/model.hpp"

namespace {

using namespace qcore::interchange;

TEST(InterchangeXmemlFcpxml, XmemlWriteAndReadRoundTripPreservesExactTicks) {
  timeline_project src;
  src.name = "Feature Reel 1";
  src.media.push_back(media_ref{
      .id = "file-1",
      .name = "A001_C001.mov",
      .path = "file://localhost/media/A001_C001.mov",
      .duration_ticks = frames_to_ticks(240, rational_rate{24, 1}).value(),
  });

  sequence seq;
  seq.id = "seq-1";
  seq.name = "Main Cut";
  seq.fps = rational_rate{24, 1};
  seq.duration_ticks = frames_to_ticks(120, rational_rate{24, 1}).value();

  track v1;
  v1.kind = track_kind::video;
  v1.index = 0;
  v1.name = "V1";
  v1.clips.push_back(clip_item{
      .id = "clip-1",
      .name = "Opening Shot",
      .media_id = "file-1",
      .start_ticks = frames_to_ticks(0, seq.fps).value(),
      .end_ticks = frames_to_ticks(72, seq.fps).value(),
      .in_ticks = frames_to_ticks(12, seq.fps).value(),
      .out_ticks = frames_to_ticks(84, seq.fps).value(),
      .effects = {},
      .color_preset_json = {},
  });
  v1.clips.push_back(clip_item{
      .id = "clip-2",
      .name = "Second Shot",
      .media_id = "file-1",
      .start_ticks = frames_to_ticks(72, seq.fps).value(),
      .end_ticks = frames_to_ticks(120, seq.fps).value(),
      .in_ticks = frames_to_ticks(100, seq.fps).value(),
      .out_ticks = frames_to_ticks(148, seq.fps).value(),
      .effects = {},
      .color_preset_json = {},
  });
  v1.transitions.push_back(transition_ref{
      .name = "Cross Dissolve",
      .start_ticks = frames_to_ticks(66, seq.fps).value(),
      .duration_ticks = frames_to_ticks(12, seq.fps).value(),
  });
  seq.tracks.push_back(std::move(v1));
  seq.markers.push_back(marker{
      .name = "VFX Cue",
      .position_ticks = frames_to_ticks(48, seq.fps).value(),
      .duration_ticks = frames_to_ticks(24, seq.fps).value(),
      .comment = "Sky replacement",
  });
  src.sequences.push_back(std::move(seq));

  const auto xml = write_xmeml(src);
  ASSERT_TRUE(xml.has_value()) << xml.error().message;

  const auto parsed = read_xmeml(xml.value());
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& dst = parsed.value();
  EXPECT_EQ(dst.source_format, "xmeml");
  ASSERT_EQ(dst.sequences.size(), 1U);
  EXPECT_EQ(dst.sequences[0].name, "Main Cut");
  EXPECT_EQ(dst.sequences[0].fps.num, 24);
  EXPECT_EQ(dst.sequences[0].fps.den, 1);
  ASSERT_EQ(dst.sequences[0].tracks.size(), 1U);
  ASSERT_EQ(dst.sequences[0].tracks[0].clips.size(), 2U);
  EXPECT_EQ(dst.sequences[0].tracks[0].clips[0].name, "Opening Shot");
  EXPECT_EQ(dst.sequences[0].tracks[0].clips[0].start_ticks,
            frames_to_ticks(0, rational_rate{24, 1}).value());
  EXPECT_EQ(dst.sequences[0].tracks[0].clips[0].end_ticks,
            frames_to_ticks(72, rational_rate{24, 1}).value());
  EXPECT_EQ(dst.sequences[0].tracks[0].clips[0].in_ticks,
            frames_to_ticks(12, rational_rate{24, 1}).value());
  EXPECT_EQ(dst.sequences[0].tracks[0].clips[0].out_ticks,
            frames_to_ticks(84, rational_rate{24, 1}).value());
  ASSERT_EQ(dst.sequences[0].tracks[0].transitions.size(), 1U);
  EXPECT_EQ(dst.sequences[0].tracks[0].transitions[0].name, "Cross Dissolve");
  ASSERT_EQ(dst.sequences[0].markers.size(), 1U);
  EXPECT_EQ(dst.sequences[0].markers[0].name, "VFX Cue");
  EXPECT_EQ(dst.sequences[0].markers[0].comment, "Sky replacement");
}

TEST(InterchangeXmemlFcpxml, XmemlReportsDroppedSpeedRampAndNestedSequence) {
  const std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<xmeml version="4">
  <sequence id="seq-v4">
    <name>Drop Test</name>
    <rate><timebase>25</timebase><ntsc>FALSE</ntsc></rate>
    <media>
      <video>
        <track>
          <clipitem id="c1">
            <name>Ramped Clip</name>
            <start>0</start>
            <end>50</end>
            <in>0</in>
            <out>50</out>
            <filter>
              <effect>
                <name>Time Remap</name>
                <effectid>timeremap</effectid>
              </effect>
            </filter>
          </clipitem>
          <clipitem id="nested-1">
            <name>Nested Comp</name>
            <start>50</start>
            <end>100</end>
            <in>0</in>
            <out>50</out>
            <sequence id="inner-seq"><name>Inner</name></sequence>
          </clipitem>
        </track>
      </video>
    </media>
  </sequence>
</xmeml>)";

  const auto parsed = read_xmeml(xml);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  EXPECT_EQ(parsed.value().source_version, "4");
  EXPECT_GT(parsed.value().report.understood_count, 0U);
  EXPECT_GE(parsed.value().report.dropped.size(), 2U);
}

TEST(InterchangeXmemlFcpxml, Fcpxml110ParsesResourcesClipsGapsAndMarkers) {
  const std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<fcpxml version="1.10">
  <resources>
    <format id="r1" frameDuration="1001/24000s" width="1920" height="1080"/>
    <asset id="r2" name="CamA_001.mov" src="file:///Volumes/Media/CamA_001.mov" duration="240240/24000s"/>
  </resources>
  <library>
    <event name="Day 1">
      <project name="Assembly">
        <sequence format="r1" duration="48048/24000s">
          <spine>
            <asset-clip ref="r2" name="Intro" offset="0s" start="24024/24000s" duration="24024/24000s">
              <marker start="12012/24000s" duration="1001/24000s" value="Beat 1" note="Music hits"/>
            </asset-clip>
            <gap name="Gap" offset="24024/24000s" duration="12012/24000s"/>
            <asset-clip ref="r2" name="Outro" offset="36036/24000s" start="0s" duration="12012/24000s"/>
          </spine>
        </sequence>
      </project>
    </event>
  </library>
</fcpxml>)";

  const auto parsed = read_fcpxml(xml);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& proj = parsed.value();
  EXPECT_EQ(proj.source_format, "fcpxml");
  EXPECT_EQ(proj.source_version, "1.10");
  ASSERT_EQ(proj.media.size(), 1U);
  EXPECT_EQ(proj.media[0].name, "CamA_001.mov");
  ASSERT_EQ(proj.sequences.size(), 1U);
  EXPECT_EQ(proj.sequences[0].fps.num, 24000);
  EXPECT_EQ(proj.sequences[0].fps.den, 1001);
  ASSERT_EQ(proj.sequences[0].tracks.size(), 1U);
  ASSERT_EQ(proj.sequences[0].tracks[0].clips.size(), 2U);
  EXPECT_EQ(proj.sequences[0].tracks[0].clips[0].name, "Intro");
  EXPECT_EQ(proj.sequences[0].tracks[0].clips[1].name, "Outro");
  EXPECT_EQ(proj.sequences[0].tracks[0].clips[1].start_ticks,
            frames_to_ticks(36, rational_rate{24000, 1001}).value());
  ASSERT_EQ(proj.sequences[0].markers.size(), 1U);
  EXPECT_EQ(proj.sequences[0].markers[0].name, "Beat 1");
}

}  // namespace
