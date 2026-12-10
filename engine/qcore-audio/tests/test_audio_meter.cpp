// qcore-audio metering path tests (audio Stage A).
//
// Peak and RMS are checked against the arithmetic in each comment, and the
// channel-separation test is the one that fails if interleaved samples are
// pooled into one channel: a meter that reports the sum of L and R looks
// plausible until the two channels differ.
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "qcore/audio/buffer.hpp"
#include "qcore/audio/errors.hpp"
#include "qcore/audio/meter.hpp"
#include "qcore/error.hpp"

namespace {

using qcore::audio::audio_buffer;
using qcore::audio::channel_count;
using qcore::audio::channel_layout;
using qcore::audio::db_from_linear;
using qcore::audio::kSilenceDb;
using qcore::audio::measure;
using qcore::audio::sample_format;

using float_storage = std::array<float, 8>;
using int_storage = std::array<std::int16_t, 8>;

[[nodiscard]] audio_buffer f32_buffer(float_storage& storage, channel_layout layout,
                                     std::int64_t frames) {
  return audio_buffer{
      .format = sample_format::f32,
      .layout = layout,
      .sample_rate = 48000,
      .frames = frames,
      .data = storage.data(),
      .sample_count = static_cast<std::size_t>(frames) * channel_count(layout)};
}

}  // namespace

TEST(AudioMeter, PeakAndRmsOfAConstantSignal) {
  // Four frames of 0.5: the peak is 0.5 and the RMS of a constant is that
  // constant, because 4 * 0.25 / 4 = 0.25 and its root is 0.5.
  float_storage storage{};
  storage.fill(0.5F);
  const auto buffer = f32_buffer(storage, channel_layout::mono, 4);
  const auto reading = measure(buffer);
  ASSERT_TRUE(reading.has_value());
  EXPECT_EQ(reading.value().channel_count, 1U);
  EXPECT_FLOAT_EQ(reading.value().channels[0].peak, 0.5F);
  EXPECT_FLOAT_EQ(reading.value().channels[0].rms, 0.5F);
}

TEST(AudioMeter, PeakIsTheLargestMagnitude) {
  // 0.5, -0.75, 0.25: the peak is 0.75 because the magnitude of -0.75 is 0.75.
  // RMS is sqrt((0.25 + 0.5625 + 0.0625) / 3) = sqrt(0.875 / 3) = 0.5400617.
  float_storage storage{0.5F, -0.75F, 0.25F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F};
  const auto buffer = f32_buffer(storage, channel_layout::mono, 3);
  const auto reading = measure(buffer);
  ASSERT_TRUE(reading.has_value());
  EXPECT_FLOAT_EQ(reading.value().channels[0].peak, 0.75F);
  EXPECT_NEAR(reading.value().channels[0].rms, 0.5400617F, 1.0e-5F);
}

TEST(AudioMeter, RmsOfASquareWaveIsItsAmplitude) {
  // +0.5, -0.5, +0.5, -0.5: every square is 0.25, so the mean square is 0.25
  // and the RMS is 0.5. A meter that summed instead of squaring would report 0.
  float_storage storage{0.5F, -0.5F, 0.5F, -0.5F, 0.0F, 0.0F, 0.0F, 0.0F};
  const auto buffer = f32_buffer(storage, channel_layout::mono, 4);
  const auto reading = measure(buffer);
  ASSERT_TRUE(reading.has_value());
  EXPECT_FLOAT_EQ(reading.value().channels[0].rms, 0.5F);
}

TEST(AudioMeter, MetersChannelsSeparately) {
  // Stereo, 2 frames, interleaved: left is (1.0, 0.0) and right is (0.0, 0.5).
  // Left peak 1.0 and RMS sqrt(1/2) = 0.70711; right peak 0.5 and RMS
  // sqrt(0.25/2) = 0.35355.
  float_storage storage{1.0F, 0.0F, 0.0F, 0.5F, 0.0F, 0.0F, 0.0F, 0.0F};
  const auto buffer = f32_buffer(storage, channel_layout::stereo, 2);
  const auto reading = measure(buffer);
  ASSERT_TRUE(reading.has_value());
  EXPECT_EQ(reading.value().channel_count, 2U);
  EXPECT_FLOAT_EQ(reading.value().channels[0].peak, 1.0F);
  EXPECT_NEAR(reading.value().channels[0].rms, 0.70710678F, 1.0e-6F);
  EXPECT_FLOAT_EQ(reading.value().channels[1].peak, 0.5F);
  EXPECT_NEAR(reading.value().channels[1].rms, 0.35355339F, 1.0e-6F);
}

TEST(AudioMeter, MetersAnIntegerBuffer) {
  // -32768 is exactly -1.0 after the conversion, so an integer buffer reads on
  // the same scale as a float one: peak 1.0, RMS sqrt(1/2).
  int_storage storage{-32768, 0, 0, 0, 0, 0, 0, 0};
  const audio_buffer buffer{.format = sample_format::s16,
                            .layout = channel_layout::mono,
                            .sample_rate = 48000,
                            .frames = 2,
                            .data = storage.data(),
                            .sample_count = 2};
  const auto reading = measure(buffer);
  ASSERT_TRUE(reading.has_value());
  EXPECT_FLOAT_EQ(reading.value().channels[0].peak, 1.0F);
  EXPECT_NEAR(reading.value().channels[0].rms, 0.70710678F, 1.0e-6F);
}

TEST(AudioMeter, MetersSilenceAsZero) {
  float_storage storage{};
  const auto buffer = f32_buffer(storage, channel_layout::mono, 4);
  const auto reading = measure(buffer);
  ASSERT_TRUE(reading.has_value());
  EXPECT_FLOAT_EQ(reading.value().channels[0].peak, 0.0F);
  EXPECT_FLOAT_EQ(reading.value().channels[0].rms, 0.0F);
  EXPECT_FLOAT_EQ(db_from_linear(reading.value().channels[0].peak), kSilenceDb);
}

TEST(AudioMeter, RefusesNonFiniteSamples) {
  // A NaN in the buffer would make every peak comparison false, so the meter
  // names where it found one instead of reporting a number.
  float_storage storage{0.5F, std::numeric_limits<float>::quiet_NaN(), 0.25F, 0.0F,
                        0.0F, 0.0F, 0.0F, 0.0F};
  const auto buffer = f32_buffer(storage, channel_layout::mono, 3);
  const auto reading = measure(buffer);
  ASSERT_FALSE(reading.has_value());
  EXPECT_EQ(reading.error().code, qcore::audio::errors::kAudioNonFiniteSample);
  EXPECT_NE(reading.error().message.find("frame 1"), std::string::npos);
  EXPECT_NE(reading.error().message.find("channel 0"), std::string::npos);
}

TEST(AudioMeter, ReportsFrameCountAndChannelCount) {
  float_storage storage{};
  const auto buffer = f32_buffer(storage, channel_layout::stereo, 3);
  const auto reading = measure(buffer);
  ASSERT_TRUE(reading.has_value());
  EXPECT_EQ(reading.value().frames, 3);
  EXPECT_EQ(reading.value().channel_count, 2U);
}

TEST(AudioMeter, DbFromLinearIsTheDecibelScale) {
  // 20 * log10: full scale is 0 dB, half is -6.0206, a quarter is -12.0412,
  // and silence is the floor rather than negative infinity.
  EXPECT_FLOAT_EQ(db_from_linear(1.0F), 0.0F);
  EXPECT_NEAR(db_from_linear(0.5F), -6.0206F, 1.0e-3F);
  EXPECT_NEAR(db_from_linear(0.25F), -12.0412F, 1.0e-3F);
  EXPECT_FLOAT_EQ(db_from_linear(0.0F), kSilenceDb);
  EXPECT_FLOAT_EQ(db_from_linear(-0.5F), kSilenceDb);
}

TEST(AudioMeter, RejectsAnInvalidBuffer) {
  float_storage storage{};
  const auto buffer = f32_buffer(storage, channel_layout::mono, 0);
  const auto reading = measure(buffer);
  ASSERT_FALSE(reading.has_value());
  EXPECT_EQ(reading.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
}
