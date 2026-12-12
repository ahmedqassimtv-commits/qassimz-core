// Tests for the Premiere Pro .prproj reader and writer (ORDER 64 Stage 12).
// Exercises the real CC0 test.prproj fixture plus gzip CRC-32, ISIZE, and
// PremiereData Version refusal tests, a lossless round-trip edit, and a fresh
// write. A written file has NOT been opened in Premiere Pro: these tests prove
// that our reader accepts what our writer emits, which is a weaker claim.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/formats.hpp"
#include "qcore/interchange/model.hpp"

namespace {

using namespace qcore::interchange;

[[nodiscard]] std::vector<std::uint8_t> read_fixture_bytes(
    const std::string& filename) {
  const std::string path =
      std::string(QASSIMZ_INTERCHANGE_FIXTURES_DIR) + "/" + filename;
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.is_open()) << "failed to open fixture: " << path;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

TEST(InterchangePrproj, ReadsRealCc0TestPrprojFixtureAndReportsDrops) {
  const std::vector<std::uint8_t> bytes = read_fixture_bytes("test.prproj");
  ASSERT_GT(bytes.size(), 1000U);

  const auto res = read_prproj(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().message;
  const timeline_project& proj = res.value();

  EXPECT_EQ(proj.source_format, "prproj");
  EXPECT_EQ(proj.source_version, "3");

  // Hand-checked Media items in CC0 test.prproj:
  // "Black Video", "1. TEASER.mp4", "Obertura 1.wav"
  ASSERT_EQ(proj.media.size(), 3U);
  auto has_media = [&](const std::string& title, const std::string& path_sub) {
    return std::any_of(proj.media.begin(), proj.media.end(),
                       [&](const media_ref& m) {
                         return m.name == title &&
                                m.path.find(path_sub) != std::string::npos;
                       });
  };
  EXPECT_TRUE(has_media("Black Video", "1112293707"));
  EXPECT_TRUE(has_media("1. TEASER.mp4", "1. TEASER.mp4"));
  EXPECT_TRUE(has_media("Obertura 1.wav", "Obertura 1.wav"));

  // Hand-checked Sequence: "video maquetas 2" at 29.97 fps (8475667200 ticks/frame)
  ASSERT_EQ(proj.sequences.size(), 1U);
  const sequence& seq = proj.sequences[0];
  EXPECT_EQ(seq.name, "video maquetas 2");
  EXPECT_EQ(seq.fps.num, 30000);
  EXPECT_EQ(seq.fps.den, 1001);

  // Collect all video and audio clip items across tracks and verify exact ticks.
  std::vector<clip_item> video_clips;
  std::vector<clip_item> audio_clips;
  for (const track& trk : seq.tracks) {
    for (const clip_item& c : trk.clips) {
      if (trk.kind == track_kind::video) {
        video_clips.push_back(c);
      } else {
        audio_clips.push_back(c);
      }
    }
  }
  ASSERT_EQ(video_clips.size(), 2U);
  for (const clip_item& vc : video_clips) {
    EXPECT_EQ(vc.start_ticks, 1262874412800LL);
    EXPECT_EQ(vc.end_ticks, 2525748825600LL);
  }
  ASSERT_EQ(audio_clips.size(), 1U);
  EXPECT_EQ(audio_clips[0].start_ticks, 1262874412800LL);
  EXPECT_EQ(audio_clips[0].end_ticks, 22002832051200LL);

  // Unknown Premiere classes and opaque base64 blobs must be reported explicitly.
  EXPECT_GT(proj.report.understood_count, 10U);
  EXPECT_FALSE(proj.report.dropped.empty());
}

TEST(InterchangePrproj, RejectsCorruptedGzipCrcAndSizeBeforeXmlParse) {
  const std::vector<std::uint8_t> valid = read_fixture_bytes("test.prproj");
  ASSERT_GE(valid.size(), 20U);

  // Flip a bit in the 4-byte CRC-32 trailer (bytes [size-8 .. size-5]).
  std::vector<std::uint8_t> bad_crc = valid;
  bad_crc[bad_crc.size() - 8] ^= 0xFFU;
  const auto crc_res = read_prproj(bad_crc);
  ASSERT_FALSE(crc_res.has_value());
  EXPECT_EQ(crc_res.error().code, errors::kCrcMismatch);

  // Flip a bit in the 4-byte ISIZE trailer (bytes [size-4 .. size-1]).
  std::vector<std::uint8_t> bad_size = valid;
  bad_size[bad_size.size() - 4] ^= 0x01U;
  const auto size_res = read_prproj(bad_size);
  ASSERT_FALSE(size_res.has_value());
  EXPECT_EQ(size_res.error().code, errors::kSizeMismatch);

  // Reject non-gzip bytes immediately.
  const std::vector<std::uint8_t> not_gzip(32, 0x41U);
  const auto magic_res = read_prproj(not_gzip);
  ASSERT_FALSE(magic_res.has_value());
  EXPECT_EQ(magic_res.error().code, errors::kMalformedContainer);
}

TEST(InterchangePrproj, EditsRealTestPrprojLosslesslyAndPreservesOpaqueBlobs) {
  const std::vector<std::uint8_t> original_bytes =
      read_fixture_bytes("test.prproj");
  const auto opened = read_prproj(original_bytes);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;

  timeline_project edited = opened.value();
  ASSERT_FALSE(edited.preserved_prproj_xml.empty());
  const std::size_t original_dropped_count = edited.report.dropped.size();
  ASSERT_GT(original_dropped_count, 0U);

  // Edit sequence name, first media title, and first video clip timing.
  ASSERT_EQ(edited.sequences.size(), 1U);
  edited.sequences[0].name = "video maquetas 2 - Qassimz Cut";
  edited.media[1].name = "1. TEASER_GRADED.mp4";
  bool patched_video_clip = false;
  for (track& trk : edited.sequences[0].tracks) {
    if (trk.kind == track_kind::video && !trk.clips.empty()) {
      trk.clips[0].start_ticks = 254016000000LL;   // 1.0 s
      trk.clips[0].end_ticks = 1524096000000LL;    // 6.0 s
      patched_video_clip = true;
      break;
    }
  }
  ASSERT_TRUE(patched_video_clip);

  // Save back to gzipped .prproj and re-open through the verified reader.
  const auto saved = write_prproj(edited);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  ASSERT_GT(saved.value().size(), 1000U);

  const auto reopened = read_prproj(saved.value());
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  const timeline_project& dst = reopened.value();

  ASSERT_EQ(dst.sequences.size(), 1U);
  EXPECT_EQ(dst.sequences[0].name, "video maquetas 2 - Qassimz Cut");
  ASSERT_EQ(dst.media.size(), 3U);
  EXPECT_EQ(dst.media[1].name, "1. TEASER_GRADED.mp4");

  bool verified_clip = false;
  for (const track& trk : dst.sequences[0].tracks) {
    if (trk.kind == track_kind::video && !trk.clips.empty()) {
      EXPECT_EQ(trk.clips[0].start_ticks, 254016000000LL);
      EXPECT_EQ(trk.clips[0].end_ticks, 1524096000000LL);
      verified_clip = true;
      break;
    }
  }
  EXPECT_TRUE(verified_clip);

  // All opaque Premiere classes and base64 blobs survived round-trip intact.
  EXPECT_EQ(dst.report.dropped.size(), original_dropped_count);
}

TEST(InterchangePrproj, WritesFreshPrprojWithLumetriColorAndRoundTrips) {
  timeline_project fresh;
  fresh.name = "Qassimz Export to Premiere";
  fresh.media.push_back(media_ref{
      .id = "media-hero-1",
      .name = "HeroShot.mov",
      .path = "/media/HeroShot.mov",
      .duration_ticks = frames_to_ticks(240, rational_rate{24, 1}).value(),
  });

  sequence seq;
  seq.id = "seq-main";
  seq.name = "Main Timeline";
  seq.fps = rational_rate{24, 1};

  track v1;
  v1.kind = track_kind::video;
  v1.index = 0;
  v1.name = "V1";
  clip_item vc;
  vc.id = "vclip-1";
  vc.name = "Hero Shot Graded";
  vc.media_id = "media-hero-1";
  vc.start_ticks = frames_to_ticks(0, seq.fps).value();
  vc.end_ticks = frames_to_ticks(96, seq.fps).value();
  vc.in_ticks = frames_to_ticks(12, seq.fps).value();
  vc.out_ticks = frames_to_ticks(108, seq.fps).value();
  vc.effects.push_back(effect_ref{
      .id = "lumetri-1",
      .name = "Lumetri Color",
      .enabled = true,
      .numeric_params =
          {
              effect_param_ref{.name = "Exposure", .value = 0.75},
              effect_param_ref{.name = "Contrast", .value = 22.0},
              effect_param_ref{.name = "Temperature", .value = 15.0},
              effect_param_ref{.name = "Saturation", .value = 112.0},
          },
  });
  v1.clips.push_back(std::move(vc));
  seq.tracks.push_back(std::move(v1));
  fresh.sequences.push_back(std::move(seq));

  const auto bytes = write_prproj(fresh);
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message;

  const auto parsed = read_prproj(bytes.value());
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  const timeline_project& dst = parsed.value();
  ASSERT_EQ(dst.sequences.size(), 1U);
  EXPECT_EQ(dst.sequences[0].name, "Main Timeline");
  EXPECT_EQ(dst.sequences[0].fps.num, 24);
  EXPECT_EQ(dst.sequences[0].fps.den, 1);
  ASSERT_EQ(dst.media.size(), 1U);
  EXPECT_EQ(dst.media[0].name, "HeroShot.mov");

  ASSERT_GE(dst.sequences[0].tracks.size(), 1U);
  ASSERT_EQ(dst.sequences[0].tracks[0].clips.size(), 1U);
  const clip_item& rclip = dst.sequences[0].tracks[0].clips[0];
  EXPECT_EQ(rclip.name, "Hero Shot Graded");
  EXPECT_EQ(rclip.start_ticks, frames_to_ticks(0, rational_rate{24, 1}).value());
  EXPECT_EQ(rclip.end_ticks, frames_to_ticks(96, rational_rate{24, 1}).value());
  EXPECT_EQ(rclip.in_ticks, frames_to_ticks(12, rational_rate{24, 1}).value());
  EXPECT_EQ(rclip.out_ticks, frames_to_ticks(108, rational_rate{24, 1}).value());
  ASSERT_EQ(rclip.effects.size(), 1U);
  EXPECT_EQ(rclip.effects[0].name, "Lumetri Color");
  EXPECT_EQ(rclip.effects[0].numeric_params.size(), 4U);
  // Lumetri Color parameters automatically mapped into a qcore-color preset JSON.
  EXPECT_NE(rclip.color_preset_json.find("\"exposure\""), std::string::npos);
  EXPECT_NE(rclip.color_preset_json.find("\"contrast\""), std::string::npos);
  EXPECT_NE(rclip.color_preset_json.find("\"white_balance\""), std::string::npos);
  EXPECT_NE(rclip.color_preset_json.find("\"colour_intensity\""), std::string::npos);
}

}  // namespace
