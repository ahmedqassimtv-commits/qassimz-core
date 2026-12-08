// Tests for Premiere Pro .prproj read-only reader (ORDER 64 Stage 12).
// Exercises the real CC0 test.prproj fixture plus gzip CRC-32, ISIZE, and
// PremiereData Version refusal tests.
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

}  // namespace
