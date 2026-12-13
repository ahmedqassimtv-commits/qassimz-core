#include <gtest/gtest.h>

#include <cstdint>
#include <utility>

#include "qcore/codec/stream.hpp"
#include "qcore/error.hpp"

namespace {

using qcore::codec::audio_stream_info;
using qcore::codec::media_descriptor;
using qcore::codec::rational_time_base;
using qcore::codec::stream_descriptor;
using qcore::codec::stream_kind;
using qcore::codec::video_stream_info;

[[nodiscard]] media_descriptor valid_media() {
  return media_descriptor{
      .container_name = "mov,mp4",
      .duration_ticks = 2540160000000LL,
      .streams = {
          stream_descriptor{
              .stream_index = 0,
              .kind = stream_kind::video,
              .codec_name = "h264",
              .time_base = rational_time_base{1, 90000},
              .duration_units = 900000,
              .details = video_stream_info{1920, 1080, 30000, 1001, "yuv420p", false}},
          stream_descriptor{
              .stream_index = 1,
              .kind = stream_kind::audio,
              .codec_name = "aac",
              .time_base = rational_time_base{1, 48000},
              .duration_units = 480000,
              .details = audio_stream_info{48000, 2, "stereo"}},
      }};
}

}  // namespace

TEST(CodecStream, AcceptsVideoAndAudioMetadata) {
  EXPECT_TRUE(qcore::codec::validate(valid_media()).has_value());
}

TEST(CodecStream, RefusesAnEmptyContainerName) {
  auto media = valid_media();
  media.container_name.clear();
  const auto checked = qcore::codec::validate(media);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(checked.error().category, "qcore.codec");
}

TEST(CodecStream, RefusesDuplicateStreamIndices) {
  auto media = valid_media();
  media.streams[1].stream_index = media.streams[0].stream_index;
  EXPECT_FALSE(qcore::codec::validate(media).has_value());
}

TEST(CodecStream, RefusesAnInvalidTimeBase) {
  auto media = valid_media();
  media.streams[0].time_base.den = 0;
  EXPECT_FALSE(qcore::codec::validate(media).has_value());
}

TEST(CodecStream, RefusesVideoWithoutVideoDetails) {
  auto media = valid_media();
  media.streams[0].details = std::monostate{};
  EXPECT_FALSE(qcore::codec::validate(media).has_value());
}

TEST(CodecStream, RefusesInvalidAudioMetadata) {
  auto media = valid_media();
  media.streams[1].details = audio_stream_info{0, 2, "stereo"};
  EXPECT_FALSE(qcore::codec::validate(media).has_value());
}

TEST(CodecStream, AllowsSubtitleAndDataStreamsWithoutVideoOrAudioDetails) {
  auto media = valid_media();
  media.streams.push_back(stream_descriptor{
      .stream_index = 2,
      .kind = stream_kind::subtitle,
      .codec_name = "mov_text",
      .time_base = rational_time_base{1, 1000},
      .duration_units = std::nullopt,
      .details = std::monostate{}});
  EXPECT_TRUE(qcore::codec::validate(media).has_value());
}

TEST(CodecStream, RefusesNegativeDuration) {
  auto media = valid_media();
  media.duration_ticks = -1;
  EXPECT_FALSE(qcore::codec::validate(media).has_value());
}

TEST(CodecStream, RefusesNegativeDurationInStreamUnits) {
  auto media = valid_media();
  media.streams[0].duration_units = -1;
  EXPECT_FALSE(qcore::codec::validate(media).has_value());
}

TEST(CodecStream, RefusesUnknownStreamKind) {
  auto media = valid_media();
  media.streams[0].kind = static_cast<stream_kind>(255);
  EXPECT_FALSE(qcore::codec::validate(media).has_value());
}
