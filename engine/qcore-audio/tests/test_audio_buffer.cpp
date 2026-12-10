// qcore-audio buffer and block descriptor tests (audio Stage A).
//
// Each test states the descriptor it builds in frames and samples, so the
// expected numbers are the arithmetic in the comment: 4 frames of stereo is
// 8 samples, 2 frames of mono is 2, and so on.
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "qcore/audio/buffer.hpp"
#include "qcore/audio/errors.hpp"
#include "qcore/error.hpp"

namespace {

using qcore::audio::audio_block;
using qcore::audio::audio_buffer;
using qcore::audio::channel_count;
using qcore::audio::channel_layout;
using qcore::audio::sample_at;
using qcore::audio::sample_format;

// 4 frames of stereo is 8 samples, which is the largest descriptor below.
using float_storage = std::array<float, 8>;
using int_storage = std::array<std::int16_t, 8>;
using byte_storage = std::array<std::uint8_t, 64>;

// A valid stereo f32 descriptor over the storage, with the caller's frame count
// and sample count so a test can make exactly one of them wrong.
[[nodiscard]] audio_buffer stereo_f32(float_storage& storage, std::int64_t frames,
                                      std::size_t sample_count) {
  return audio_buffer{.format = sample_format::f32,
                      .layout = channel_layout::stereo,
                      .sample_rate = 48000,
                      .frames = frames,
                      .data = storage.data(),
                      .sample_count = sample_count};
}

}  // namespace

TEST(AudioBuffer, ChannelCountMatchesLayouts) {
  EXPECT_EQ(channel_count(channel_layout::mono), 1U);
  EXPECT_EQ(channel_count(channel_layout::stereo), 2U);
  EXPECT_EQ(channel_count(channel_layout::surround_5_1), 6U);
  EXPECT_EQ(channel_count(channel_layout::surround_7_1), 8U);
  EXPECT_EQ(channel_count(static_cast<channel_layout>(4)), 0U);
}

TEST(AudioBuffer, AcceptsTightlyPackedStereoF32) {
  // 4 frames of 2 channels is 8 samples of 4 bytes, which is the storage.
  float_storage storage{};
  const auto buffer = stereo_f32(storage, 4, 8);
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_TRUE(checked.has_value());
}

TEST(AudioBuffer, AcceptsAnIntegerBuffer) {
  // The same shape in s16: 8 samples of 2 bytes.
  int_storage storage{};
  const audio_buffer buffer{.format = sample_format::s16,
                            .layout = channel_layout::stereo,
                            .sample_rate = 44100,
                            .frames = 4,
                            .data = storage.data(),
                            .sample_count = 8};
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_TRUE(checked.has_value());
}

TEST(AudioBuffer, RejectsZeroFrames) {
  float_storage storage{};
  const auto buffer = stereo_f32(storage, 0, 0);
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
  EXPECT_STREQ(checked.error().category.c_str(), qcore::audio::errors::kCategory);
}

TEST(AudioBuffer, RejectsShortSampleCount) {
  // 4 frames of stereo need 8 samples; 7 would let a reader walk off the end.
  float_storage storage{};
  const auto buffer = stereo_f32(storage, 4, 7);
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
  EXPECT_NE(checked.error().message.find("sample_count 7"), std::string::npos);
  EXPECT_NE(checked.error().message.find('8'), std::string::npos);
}

TEST(AudioBuffer, RejectsNullData) {
  float_storage storage{};
  auto buffer = stereo_f32(storage, 4, 8);
  buffer.data = nullptr;
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
  EXPECT_NE(checked.error().message.find("null"), std::string::npos);
}

TEST(AudioBuffer, RejectsUnknownFormat) {
  // 2 is not one of the two v1 formats, so the sample size is undefined and the
  // descriptor is refused rather than guessed at.
  float_storage storage{};
  auto buffer = stereo_f32(storage, 4, 8);
  buffer.format = static_cast<sample_format>(2);
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioUnsupportedSampleFormat);
  EXPECT_NE(checked.error().message.find("unknown sample format"), std::string::npos);
}

TEST(AudioBuffer, RejectsUnknownLayout) {
  // With an unknown layout there is no channel count, so frames times channels
  // has no value to check sample_count against.
  float_storage storage{};
  auto buffer = stereo_f32(storage, 4, 8);
  buffer.layout = static_cast<channel_layout>(9);
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioInvalidChannelLayout);
}

TEST(AudioBuffer, RejectsRateOutOfRange) {
  float_storage storage{};
  auto below = stereo_f32(storage, 4, 8);
  below.sample_rate = 0;
  const auto low = qcore::audio::validate(below);
  ASSERT_FALSE(low.has_value());
  EXPECT_EQ(low.error().code, qcore::audio::errors::kAudioInvalidSampleRate);
  EXPECT_NE(low.error().message.find("outside"), std::string::npos);

  auto above = stereo_f32(storage, 4, 8);
  above.sample_rate = 400000;
  const auto high = qcore::audio::validate(above);
  ASSERT_FALSE(high.has_value());
  EXPECT_EQ(high.error().code, qcore::audio::errors::kAudioInvalidSampleRate);
}

TEST(AudioBuffer, RejectsOverflowingFrameCount) {
  // Eight channels and INT64_MAX frames: the product the descriptor is checked
  // against does not fit in 64 bits, so it wraps and would validate a buffer
  // smaller than it claims. Two channels would not overflow the unsigned
  // product, which is why this test uses the widest layout.
  float_storage storage{};
  auto buffer = stereo_f32(storage, std::numeric_limits<std::int64_t>::max(), 8);
  buffer.layout = channel_layout::surround_7_1;
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
  EXPECT_NE(checked.error().message.find("overflows"), std::string::npos);
}

TEST(AudioBuffer, RejectsMisalignedData) {
  // One byte into a byte array is not aligned for a 4-byte float, and reading
  // through that pointer is undefined on some targets.
  byte_storage storage{};
  const audio_buffer buffer{.format = sample_format::f32,
                            .layout = channel_layout::stereo,
                            .sample_rate = 48000,
                            .frames = 2,
                            .data = storage.data() + 1,
                            .sample_count = 4};
  const auto checked = qcore::audio::validate(buffer);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioBufferMisaligned);
  EXPECT_NE(checked.error().message.find("aligned"), std::string::npos);
}

TEST(AudioBuffer, BlockReportsEndFrame) {
  // A block at 480 for 2 frames ends just past 482.
  float_storage storage{};
  const audio_block block{.buffer = stereo_f32(storage, 2, 4), .start_frame = 480};
  const auto end = qcore::audio::end_frame(block);
  ASSERT_TRUE(end.has_value());
  EXPECT_EQ(end.value(), 482);
}

TEST(AudioBuffer, BlockAcceptsNegativeStart) {
  // A block is a window on a stream, not an array index: a block that began
  // before zero is legal and ends inside the stream.
  float_storage storage{};
  const audio_block block{.buffer = stereo_f32(storage, 2, 4), .start_frame = -480};
  const auto end = qcore::audio::end_frame(block);
  ASSERT_TRUE(end.has_value());
  EXPECT_EQ(end.value(), -478);
  ASSERT_TRUE(qcore::audio::validate(block).has_value());
}

TEST(AudioBuffer, BlockRejectsOverflowingEnd) {
  // start_frame plus frames past int64 wraps a position to the other end of
  // the stream, so it is refused.
  float_storage storage{};
  const audio_block block{.buffer = stereo_f32(storage, 2, 4),
                          .start_frame = std::numeric_limits<std::int64_t>::max() - 1};
  const auto end = qcore::audio::end_frame(block);
  ASSERT_FALSE(end.has_value());
  EXPECT_EQ(end.error().code, qcore::audio::errors::kAudioBlockOverflow);

  const auto checked = qcore::audio::validate(block);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioBlockOverflow);
}

TEST(AudioBuffer, BlockValidatesTheBufferFirst) {
  float_storage storage{};
  const audio_block block{.buffer = stereo_f32(storage, 0, 0), .start_frame = 0};
  const auto checked = qcore::audio::validate(block);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
}

TEST(AudioBuffer, SampleAtIndexReadsBothFormats) {
  // Frame 1, channel 1 of the interleaved stereo layout is sample index 3.
  float_storage floats{};
  floats[3] = 0.75F;
  const auto float_buffer = stereo_f32(floats, 2, 4);
  const auto from_float = sample_at(float_buffer, 1, 1);
  ASSERT_TRUE(from_float.has_value());
  EXPECT_FLOAT_EQ(from_float.value(), 0.75F);

  int_storage integers{};
  integers[3] = 16384;
  const audio_buffer int_buffer{.format = sample_format::s16,
                               .layout = channel_layout::stereo,
                               .sample_rate = 48000,
                               .frames = 2,
                               .data = integers.data(),
                               .sample_count = 4};
  const auto from_int = sample_at(int_buffer, 1, 1);
  ASSERT_TRUE(from_int.has_value());
  EXPECT_FLOAT_EQ(from_int.value(), 0.5F);
}

TEST(AudioBuffer, SampleAtIndexRefusesOutOfRange) {
  float_storage storage{};
  const auto buffer = stereo_f32(storage, 2, 4);
  // Two frames, so frame 2 is one past the end.
  const auto past_last_frame = sample_at(buffer, 2, 0);
  ASSERT_FALSE(past_last_frame.has_value());
  EXPECT_EQ(past_last_frame.error().code,
            qcore::audio::errors::kAudioSampleIndexOutOfRange);

  // Two channels, so channel 2 is one past the end.
  const auto past_last_channel = sample_at(buffer, 0, 2);
  ASSERT_FALSE(past_last_channel.has_value());
  EXPECT_EQ(past_last_channel.error().code,
            qcore::audio::errors::kAudioSampleIndexOutOfRange);

  // A negative frame is outside the buffer even though it is a valid position
  // on a stream.
  const auto before_first = sample_at(buffer, -1, 0);
  ASSERT_FALSE(before_first.has_value());
  EXPECT_EQ(before_first.error().code,
            qcore::audio::errors::kAudioSampleIndexOutOfRange);
}

TEST(AudioBuffer, SampleAtIndexRefusesAnInvalidBuffer) {
  float_storage storage{};
  const auto buffer = stereo_f32(storage, 2, 3);
  const auto checked = sample_at(buffer, 0, 0);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
}
