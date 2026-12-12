// One fixture per interchange construct (ORDER 64 Stages 9 to 11).
//
// The fixtures in this file are written by hand and are deliberately small:
// each one carries exactly one construct, so a failure names the construct
// rather than the document. Ticks are asserted against the exact integer
// timebase, never against a float.
//
// Nothing here compares our output with another application's output, and no
// test in this file claims parity with any other application.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/formats.hpp"
#include "qcore/interchange/model.hpp"

namespace {

using namespace qcore::interchange;

constexpr std::int64_t kTicks24 = 254016000000LL / 24LL;   // one frame at 24 fps
constexpr std::int64_t kTicks25 = 254016000000LL / 25LL;   // one frame at 25 fps

// XMEML v4: clipitem with a file reference, a transitionitem, and a marker.
TEST(InterchangeConstructs, XmemlV4ClipItemFileTransitionAndMarker) {
  const std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<xmeml version="4">
  <sequence id="s1">
    <name>V4 Constructs</name>
    <rate><timebase>25</timebase><ntsc>FALSE</ntsc></rate>
    <media>
      <video>
        <track>
          <clipitem id="c1">
            <name>Shot A</name>
            <rate><timebase>25</timebase><ntsc>FALSE</ntsc></rate>
            <start>0</start>
            <end>50</end>
            <in>25</in>
            <out>75</out>
            <file id="f1">
              <name>A001.mov</name>
              <pathurl>file://localhost/media/A001.mov</pathurl>
              <duration>500</duration>
            </file>
          </clipitem>
          <transitionitem>
            <name>Cross Dissolve</name>
            <start>38</start>
            <end>50</end>
            <effect><name>Cross Dissolve</name><effectid>Cross Dissolve</effectid></effect>
          </transitionitem>
        </track>
      </video>
    </media>
    <marker>
      <name>Beat</name>
      <in>10</in>
      <out>20</out>
    </marker>
  </sequence>
</xmeml>)";

  const auto parsed = read_xmeml(xml);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& proj = parsed.value();
  EXPECT_EQ(proj.source_format, "xmeml");
  EXPECT_EQ(proj.source_version, "4");
  ASSERT_EQ(proj.sequences.size(), 1U);
  const sequence& seq = proj.sequences[0];
  EXPECT_EQ(seq.name, "V4 Constructs");
  EXPECT_EQ(seq.fps.num, 25);
  EXPECT_EQ(seq.fps.den, 1);

  ASSERT_EQ(seq.tracks.size(), 1U);
  EXPECT_EQ(seq.tracks[0].kind, track_kind::video);
  EXPECT_EQ(seq.tracks[0].name, "V1");
  ASSERT_EQ(seq.tracks[0].clips.size(), 1U);
  const clip_item& clip = seq.tracks[0].clips[0];
  EXPECT_EQ(clip.name, "Shot A");
  EXPECT_EQ(clip.start_ticks, 0);
  EXPECT_EQ(clip.end_ticks, 50 * kTicks25);
  EXPECT_EQ(clip.in_ticks, 25 * kTicks25);
  EXPECT_EQ(clip.out_ticks, 75 * kTicks25);

  ASSERT_FALSE(proj.media.empty());
  bool found_path = false;
  for (const media_ref& m : proj.media) {
    if (m.path.find("A001.mov") != std::string::npos) {
      found_path = true;
    }
  }
  EXPECT_TRUE(found_path);

  ASSERT_EQ(seq.tracks[0].transitions.size(), 1U);
  EXPECT_EQ(seq.tracks[0].transitions[0].name, "Cross Dissolve");
  EXPECT_EQ(seq.tracks[0].transitions[0].start_ticks, 38 * kTicks25);
  EXPECT_EQ(seq.tracks[0].transitions[0].duration_ticks, 12 * kTicks25);

  ASSERT_EQ(seq.markers.size(), 1U);
  EXPECT_EQ(seq.markers[0].name, "Beat");
  EXPECT_EQ(seq.markers[0].position_ticks, 10 * kTicks25);
  EXPECT_GT(proj.report.understood_count, 0U);
}

// XMEML v5: a video group and an audio group keep their kinds and their names.
TEST(InterchangeConstructs, XmemlV5VideoAndAudioGroupsKeepTheirKinds) {
  const std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<xmeml version="5">
  <sequence id="s1">
    <name>Two Groups</name>
    <rate><timebase>24</timebase><ntsc>FALSE</ntsc></rate>
    <media>
      <video>
        <track>
          <clipitem id="v1"><name>Picture</name><start>0</start><end>24</end><in>0</in><out>24</out></clipitem>
        </track>
      </video>
      <audio>
        <track>
          <clipitem id="a1"><name>Dialogue</name><start>0</start><end>24</end><in>0</in><out>24</out></clipitem>
        </track>
      </audio>
    </media>
  </sequence>
</xmeml>)";

  const auto parsed = read_xmeml(xml);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& proj = parsed.value();
  EXPECT_EQ(proj.source_version, "5");
  ASSERT_EQ(proj.sequences.size(), 1U);
  ASSERT_EQ(proj.sequences[0].tracks.size(), 2U);
  EXPECT_EQ(proj.sequences[0].tracks[0].kind, track_kind::video);
  EXPECT_EQ(proj.sequences[0].tracks[0].name, "V1");
  EXPECT_EQ(proj.sequences[0].tracks[1].kind, track_kind::audio);
  EXPECT_EQ(proj.sequences[0].tracks[1].name, "A1");
  ASSERT_EQ(proj.sequences[0].tracks[1].clips.size(), 1U);
  EXPECT_EQ(proj.sequences[0].tracks[1].clips[0].name, "Dialogue");
}

// OTIO: a Gap advances the cursor, a Clip lands after it, a Transition and a
// track level Marker are recorded.
TEST(InterchangeConstructs, OtioGapAdvancesCursorAndTransitionIsRecorded) {
  const std::string json = R"({
    "OTIO_SCHEMA": "Timeline.1",
    "name": "Constructs",
    "tracks": {
      "OTIO_SCHEMA": "Stack.1",
      "children": [{
        "OTIO_SCHEMA": "Track.1",
        "name": "V1",
        "kind": "Video",
        "markers": [{
          "OTIO_SCHEMA": "Marker.2",
          "name": "Beat",
          "comment": "music hits",
          "marked_range": {
            "OTIO_SCHEMA": "TimeRange.1",
            "start_time": {"OTIO_SCHEMA": "RationalTime.1", "value": 24, "rate": 24},
            "duration": {"OTIO_SCHEMA": "RationalTime.1", "value": 1, "rate": 24}
          }
        }],
        "children": [
          {
            "OTIO_SCHEMA": "Gap.1",
            "source_range": {
              "OTIO_SCHEMA": "TimeRange.1",
              "start_time": {"OTIO_SCHEMA": "RationalTime.1", "value": 0, "rate": 24},
              "duration": {"OTIO_SCHEMA": "RationalTime.1", "value": 24, "rate": 24}
            }
          },
          {
            "OTIO_SCHEMA": "Clip.2",
            "name": "Shot 01",
            "source_range": {
              "OTIO_SCHEMA": "TimeRange.1",
              "start_time": {"OTIO_SCHEMA": "RationalTime.1", "value": 10, "rate": 24},
              "duration": {"OTIO_SCHEMA": "RationalTime.1", "value": 48, "rate": 24}
            },
            "media_reference": {
              "OTIO_SCHEMA": "ExternalReference.1",
              "name": "Shot01.exr",
              "target_url": "file:///media/Shot01.exr"
            }
          },
          {
            "OTIO_SCHEMA": "Transition.1",
            "name": "Cross Dissolve",
            "in_offset": {"OTIO_SCHEMA": "RationalTime.1", "value": 12, "rate": 24},
            "out_offset": {"OTIO_SCHEMA": "RationalTime.1", "value": 12, "rate": 24}
          }
        ]
      }]
    }
  })";

  const auto parsed = read_otio(json);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& proj = parsed.value();
  ASSERT_EQ(proj.sequences.size(), 1U);
  const sequence& seq = proj.sequences[0];
  ASSERT_EQ(seq.tracks.size(), 1U);
  ASSERT_EQ(seq.tracks[0].clips.size(), 1U);
  const clip_item& clip = seq.tracks[0].clips[0];
  EXPECT_EQ(clip.name, "Shot 01");
  // The leading 24 frame Gap puts the clip at 1.0 s and it runs 48 frames.
  EXPECT_EQ(clip.start_ticks, 24 * kTicks24);
  EXPECT_EQ(clip.end_ticks, 72 * kTicks24);
  EXPECT_EQ(clip.in_ticks, 10 * kTicks24);

  ASSERT_EQ(seq.tracks[0].transitions.size(), 1U);
  EXPECT_EQ(seq.tracks[0].transitions[0].name, "Cross Dissolve");
  EXPECT_EQ(seq.tracks[0].transitions[0].start_ticks, 60 * kTicks24);
  EXPECT_EQ(seq.tracks[0].transitions[0].duration_ticks, 24 * kTicks24);

  ASSERT_EQ(seq.markers.size(), 1U);
  EXPECT_EQ(seq.markers[0].name, "Beat");
  EXPECT_EQ(seq.markers[0].position_ticks, 24 * kTicks24);

  ASSERT_FALSE(proj.media.empty());
  bool found = false;
  for (const media_ref& m : proj.media) {
    if (m.path.find("Shot01.exr") != std::string::npos) {
      found = true;
    }
  }
  EXPECT_TRUE(found);
}

// FCPXML 1.9: asset-clip offsets, a gap between clips, and a clip marker.
TEST(InterchangeConstructs, Fcpxml19AssetClipGapAndMarkerTicks) {
  const std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<fcpxml version="1.9">
  <resources>
    <format id="r1" frameDuration="1/24s" width="1920" height="1080"/>
    <asset id="r2" name="CamB.mov" src="file:///media/CamB.mov" duration="240/24s"/>
  </resources>
  <library>
    <event name="Day 2">
      <project name="Constructs">
        <sequence format="r1" duration="120/24s">
          <spine>
            <asset-clip ref="r2" name="Take 1" offset="0s" start="12/24s" duration="48/24s">
              <marker start="24/24s" duration="1/24s" value="Cue" note="check"/>
            </asset-clip>
            <gap name="G" offset="48/24s" duration="24/24s"/>
            <asset-clip ref="r2" name="Take 2" offset="72/24s" start="0s" duration="24/24s"/>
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
  EXPECT_EQ(proj.source_version, "1.9");
  ASSERT_EQ(proj.media.size(), 1U);
  EXPECT_EQ(proj.media[0].name, "CamB.mov");
  ASSERT_EQ(proj.sequences.size(), 1U);
  const sequence& seq = proj.sequences[0];
  EXPECT_EQ(seq.fps.num, 24);
  EXPECT_EQ(seq.fps.den, 1);
  ASSERT_EQ(seq.tracks.size(), 1U);
  ASSERT_EQ(seq.tracks[0].clips.size(), 2U);
  EXPECT_EQ(seq.tracks[0].clips[0].name, "Take 1");
  EXPECT_EQ(seq.tracks[0].clips[0].start_ticks, 0);
  EXPECT_EQ(seq.tracks[0].clips[0].in_ticks, 12 * kTicks24);
  EXPECT_EQ(seq.tracks[0].clips[0].end_ticks, 48 * kTicks24);
  EXPECT_EQ(seq.tracks[0].clips[1].name, "Take 2");
  EXPECT_EQ(seq.tracks[0].clips[1].start_ticks, 72 * kTicks24);
  ASSERT_EQ(seq.markers.size(), 1U);
  EXPECT_EQ(seq.markers[0].name, "Cue");
  EXPECT_EQ(seq.markers[0].position_ticks, 24 * kTicks24);
}

// EDL CMX 3600: a cut with a clip name, a dissolve, and a semicolon timecode.
TEST(InterchangeConstructs, EdlCmx3600DissolveClipNameAndSemicolonTimecode) {
  const std::string edl =
      "TITLE: CONSTRUCT TEST\n"
      "FCM: NON-DROP FRAME\n"
      "001  A001  V  C        00:00:00:00 00:00:02:00 01:00:00:00 01:00:02:00\n"
      "* FROM CLIP NAME: SHOT_A.MOV\n"
      "002  A002  V  D  024   00:00:02:00 00:00:04:00 01:00:02:00 01:00:04:00\n";

  const auto parsed = read_edl(edl, rational_rate{24, 1});
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& proj = parsed.value();
  ASSERT_EQ(proj.sequences.size(), 1U);
  const sequence& seq = proj.sequences[0];
  EXPECT_EQ(seq.name, "CONSTRUCT TEST");
  ASSERT_EQ(seq.tracks.size(), 1U);
  ASSERT_EQ(seq.tracks[0].clips.size(), 2U);
  EXPECT_EQ(seq.tracks[0].clips[0].name, "SHOT_A.MOV");
  EXPECT_EQ(seq.tracks[0].clips[0].in_ticks, 0);
  EXPECT_EQ(seq.tracks[0].clips[0].out_ticks, 48 * kTicks24);
  ASSERT_EQ(seq.tracks[0].transitions.size(), 1U);
  EXPECT_EQ(seq.tracks[0].transitions[0].name, "Dissolve");
  EXPECT_EQ(seq.tracks[0].transitions[0].duration_ticks, 24 * kTicks24);

  // A semicolon timecode is accepted. The reader converts it with nominal
  // frame arithmetic (30 frames per second for 29.97), so the tick value is
  // exactly one second of the declared rate. Drop-frame frame numbering is not
  // applied, and this test states that behaviour rather than assuming it.
  const std::string drop_frame =
      "TITLE: DF\n"
      "001  A001  V  C        00:00:01;00 00:00:02;00 00:00:00;00 00:00:01;00\n";
  const auto df = read_edl(drop_frame, rational_rate{30000, 1001});
  ASSERT_TRUE(df.has_value()) << df.error().message;
  ASSERT_EQ(df.value().sequences.size(), 1U);
  ASSERT_EQ(df.value().sequences[0].tracks.size(), 1U);
  ASSERT_EQ(df.value().sequences[0].tracks[0].clips.size(), 1U);
  EXPECT_EQ(df.value().sequences[0].tracks[0].clips[0].in_ticks,
            frames_to_ticks(30, rational_rate{30000, 1001}).value());
}

// XMEML writer: a video track and an audio track survive a round trip with
// their kinds, names, clips, transition and marker intact.
TEST(InterchangeConstructs, XmemlWriterRoundTripsVideoAndAudioTracks) {
  timeline_project src;
  src.name = "Round Trip";
  src.media.push_back(media_ref{.id = "m1",
                                .name = "A002.mov",
                                .path = "file:///media/A002.mov",
                                .duration_ticks = frames_to_ticks(240, rational_rate{24, 1}).value()});

  sequence seq;
  seq.id = "seq1";
  seq.name = "Assembly";
  seq.fps = rational_rate{24, 1};
  seq.duration_ticks = frames_to_ticks(96, seq.fps).value();

  track v1;
  v1.kind = track_kind::video;
  v1.index = 0;
  v1.name = "V1";
  clip_item video_clip;
  video_clip.id = "vc1";
  video_clip.name = "Picture";
  video_clip.media_id = "m1";
  video_clip.start_ticks = 0;
  video_clip.end_ticks = frames_to_ticks(48, seq.fps).value();
  video_clip.in_ticks = 0;
  video_clip.out_ticks = frames_to_ticks(48, seq.fps).value();
  v1.clips.push_back(std::move(video_clip));
  v1.transitions.push_back(transition_ref{.name = "Cross Dissolve",
                                          .start_ticks = frames_to_ticks(36, seq.fps).value(),
                                          .duration_ticks = frames_to_ticks(12, seq.fps).value()});

  track a1;
  a1.kind = track_kind::audio;
  a1.index = 0;
  a1.name = "A1";
  clip_item audio_clip;
  audio_clip.id = "ac1";
  audio_clip.name = "Dialogue";
  audio_clip.media_id = "m1";
  audio_clip.start_ticks = 0;
  audio_clip.end_ticks = frames_to_ticks(96, seq.fps).value();
  audio_clip.in_ticks = 0;
  audio_clip.out_ticks = frames_to_ticks(96, seq.fps).value();
  a1.clips.push_back(std::move(audio_clip));

  seq.tracks.push_back(std::move(v1));
  seq.tracks.push_back(std::move(a1));
  marker cue;
  cue.name = "Cue";
  cue.position_ticks = frames_to_ticks(24, seq.fps).value();
  cue.duration_ticks = 0;
  seq.markers.push_back(std::move(cue));
  const rational_rate seq_fps = seq.fps;
  src.sequences.push_back(std::move(seq));

  const auto xml = write_xmeml(src);
  ASSERT_TRUE(xml.has_value()) << xml.error().message;
  const auto parsed = read_xmeml(xml.value());
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const sequence& out = parsed.value().sequences[0];
  ASSERT_EQ(out.tracks.size(), 2U);
  EXPECT_EQ(out.tracks[0].kind, track_kind::video);
  EXPECT_EQ(out.tracks[1].kind, track_kind::audio);
  EXPECT_EQ(out.tracks[0].name, "V1");
  EXPECT_EQ(out.tracks[1].name, "A1");
  ASSERT_EQ(out.tracks[0].clips.size(), 1U);
  EXPECT_EQ(out.tracks[0].clips[0].end_ticks, frames_to_ticks(48, seq_fps).value());
  ASSERT_EQ(out.tracks[0].transitions.size(), 1U);
  EXPECT_EQ(out.tracks[0].transitions[0].duration_ticks,
            frames_to_ticks(12, seq_fps).value());
  ASSERT_EQ(out.markers.size(), 1U);
  EXPECT_EQ(out.markers[0].position_ticks, frames_to_ticks(24, seq_fps).value());
}

}  // namespace

TEST(InterchangeConstructs, FramesToTicksIsExactPastTenMinutesAndRefusesOverflow) {
  // This module keeps its own rate type and hands the arithmetic to
  // qcore-media, so a long timeline converts exactly instead of overflowing
  // the way the old local multiply did. At 60000/1001 one frame is
  // 4,237,833,600 ticks, so 36,273 frames (10 minutes 5.17 s of 59.94) is
  // 153,718,938,172,800 ticks and the next frame is 153,723,176,006,400.
  const rational_rate ntsc60{60000, 1001};
  const auto before = frames_to_ticks(36273, ntsc60);
  ASSERT_TRUE(before.has_value());
  EXPECT_EQ(before.value(), 153718938172800LL);
  const auto boundary = frames_to_ticks(36274, ntsc60);
  ASSERT_TRUE(boundary.has_value());
  EXPECT_EQ(boundary.value(), 153723176006400LL);
  // An hour of 59.94 is 216,000 frames, which is 915,372,057,600,000 ticks.
  const auto hour = frames_to_ticks(216000, ntsc60);
  ASSERT_TRUE(hour.has_value());
  EXPECT_EQ(hour.value(), 915372057600000LL);
  // A count whose ticks do not fit in int64 is reported, never returned as a
  // plausible tick: 2,176,435,630 frames is 9,223,372,041,051,168,000 ticks,
  // past 9,223,372,036,854,775,807, while 2,176,435,629 frames still fits.
  const auto last = frames_to_ticks(2176435629LL, ntsc60);
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last.value(), 9223372036813334400LL);
  const auto past = frames_to_ticks(2176435630LL, ntsc60);
  ASSERT_FALSE(past.has_value());
  EXPECT_EQ(past.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(past.error().message.find("overflow"), std::string::npos);
  // A rate with no meaning is refused too, rather than read as zero ticks.
  const auto bad_rate = frames_to_ticks(1, rational_rate{0, 1});
  ASSERT_FALSE(bad_rate.has_value());
}
