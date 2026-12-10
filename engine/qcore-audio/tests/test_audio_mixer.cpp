// qcore-audio mix bus tests (audio Stage A).
//
// Each expected sample is the sum written in the comment beside it, so a bus
// that averages instead of summing, applies a gain to the wrong input, drops a
// channel, or clamps at full scale fails a test rather than passing quietly.
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>

#include "qcore/audio/buffer.hpp"
#include "qcore/audio/errors.hpp"
#include "qcore/audio/mixer.hpp"
#include "qcore/error.hpp"

namespace {

using qcore::audio::audio_buffer;
using qcore::audio::channel_count;
using qcore::audio::channel_layout;
using qcore::audio::mix;
using qcore::audio::mix_input;
using qcore::audio::sample_format;

// 4 frames of stereo is 8 samples, which is the largest buffer below.
using float_storage = std::array<float, 8>;
using int_storage = std::array<std::int16_t, 8>;

// The bus in these tests mixes 2 frames of stereo, which is 4 samples: the
// four storage slots past that are not the bus's to touch, and a test that
// asserted on them would be asserting on the test's own array.
constexpr std::size_t kMixedSamples = 4;

// A valid f32 descriptor over the storage, with sample_count derived from the
// frame count and layout so it is never the thing a test accidentally breaks.
[[nodiscard]] audio_buffer f32_buffer(float_storage& storage, channel_layout layout,
                                     std::int64_t frames, std::uint32_t rate = 48000) {
  return audio_buffer{
      .format = sample_format::f32,
      .layout = layout,
      .sample_rate = rate,
      .frames = frames,
      .data = storage.data(),
      .sample_count = static_cast<std::size_t>(frames) * channel_count(layout)};
}

}  // namespace

TEST(AudioMixer, MixesTwoInputsWithGain) {
  // 0.5 * 1.0 + 0.25 * 2.0 = 1.0 on every sample.
  float_storage destination_storage{};
  float_storage first_storage{};
  float_storage second_storage{};
  first_storage.fill(0.5F);
  second_storage.fill(0.25F);
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto first = f32_buffer(first_storage, channel_layout::stereo, 2);
  const auto second = f32_buffer(second_storage, channel_layout::stereo, 2);
  const mix_input inputs[2] = {{&first, 1.0F}, {&second, 2.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_TRUE(mixed.has_value());
  for (std::size_t index = 0; index < kMixedSamples; ++index) {
    EXPECT_FLOAT_EQ(destination_storage[index], 1.0F);
  }
}

TEST(AudioMixer, AppliesEachGainToItsOwnInput) {
  // 1.0 * 0.25 + 2.0 * 0.5 = 1.25. Swapping the two gains would give 1.0, and
  // applying one gain to both inputs would give 0.75 or 1.5.
  float_storage destination_storage{};
  float_storage first_storage{};
  float_storage second_storage{};
  first_storage.fill(1.0F);
  second_storage.fill(2.0F);
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto first = f32_buffer(first_storage, channel_layout::stereo, 2);
  const auto second = f32_buffer(second_storage, channel_layout::stereo, 2);
  const mix_input inputs[2] = {{&first, 0.25F}, {&second, 0.5F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_TRUE(mixed.has_value());
  for (std::size_t index = 0; index < kMixedSamples; ++index) {
    EXPECT_FLOAT_EQ(destination_storage[index], 1.25F);
  }
}

TEST(AudioMixer, MixesEveryChannelAndFrame) {
  // Stereo, 2 frames, interleaved: frame 0 is (0.1, 0.2), frame 1 is (0.3, 0.4).
  // A bus that treated the buffer as one channel of 4 frames would leave the
  // second half of these samples wrong.
  float_storage destination_storage{};
  float_storage first_storage{0.1F, 0.2F, 0.3F, 0.4F, 0.0F, 0.0F, 0.0F, 0.0F};
  float_storage second_storage{0.5F, 0.6F, 0.7F, 0.8F, 0.0F, 0.0F, 0.0F, 0.0F};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto first = f32_buffer(first_storage, channel_layout::stereo, 2);
  const auto second = f32_buffer(second_storage, channel_layout::stereo, 2);
  const mix_input inputs[2] = {{&first, 1.0F}, {&second, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_TRUE(mixed.has_value());
  EXPECT_FLOAT_EQ(destination_storage[0], 0.6F);
  EXPECT_FLOAT_EQ(destination_storage[1], 0.8F);
  EXPECT_FLOAT_EQ(destination_storage[2], 1.0F);
  EXPECT_FLOAT_EQ(destination_storage[3], 1.2F);
  // The samples past the frame count are not the bus's to touch.
  EXPECT_FLOAT_EQ(destination_storage[4], 0.0F);
}

TEST(AudioMixer, DoesNotClampTheBus) {
  // 0.8 + 0.8 = 1.6 at the bus. Clamping here would hide the overdrive from
  // the meter that is supposed to show it.
  float_storage destination_storage{};
  float_storage first_storage{};
  float_storage second_storage{};
  first_storage.fill(0.8F);
  second_storage.fill(0.8F);
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto first = f32_buffer(first_storage, channel_layout::stereo, 2);
  const auto second = f32_buffer(second_storage, channel_layout::stereo, 2);
  const mix_input inputs[2] = {{&first, 1.0F}, {&second, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_TRUE(mixed.has_value());
  for (std::size_t index = 0; index < kMixedSamples; ++index) {
    EXPECT_FLOAT_EQ(destination_storage[index], 1.6F);
  }
}

TEST(AudioMixer, WritesSilenceWhenThereAreNoInputs) {
  // A bus with no inputs is silence, not whatever the destination held before:
  // a stale buffer that survives a mix is the failure nobody notices.
  float_storage destination_storage{};
  destination_storage.fill(0.5F);
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const std::span<const mix_input> no_inputs{};

  const auto mixed = mix(destination, no_inputs);
  ASSERT_TRUE(mixed.has_value());
  for (std::size_t index = 0; index < kMixedSamples; ++index) {
    EXPECT_FLOAT_EQ(destination_storage[index], 0.0F);
  }
}

TEST(AudioMixer, ZeroGainSilencesOneInput) {
  // 0.5 * 0.0 + 0.25 * 1.0 = 0.25: a muted input contributes nothing rather
  // than being refused.
  float_storage destination_storage{};
  float_storage first_storage{};
  float_storage second_storage{};
  first_storage.fill(0.5F);
  second_storage.fill(0.25F);
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto first = f32_buffer(first_storage, channel_layout::stereo, 2);
  const auto second = f32_buffer(second_storage, channel_layout::stereo, 2);
  const mix_input inputs[2] = {{&first, 0.0F}, {&second, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_TRUE(mixed.has_value());
  for (std::size_t index = 0; index < kMixedSamples; ++index) {
    EXPECT_FLOAT_EQ(destination_storage[index], 0.25F);
  }
}

TEST(AudioMixer, RejectsLayoutMismatch) {
  // Mixing mono into stereo is a channel-map decision, not something the bus
  // guesses at.
  float_storage destination_storage{};
  float_storage input_storage{};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto input = f32_buffer(input_storage, channel_layout::mono, 2);
  const mix_input inputs[1] = {{&input, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code, qcore::audio::errors::kAudioLayoutMismatch);
  EXPECT_NE(mixed.error().message.find("mix input 0"), std::string::npos);
}

TEST(AudioMixer, RejectsFrameCountMismatch) {
  float_storage destination_storage{};
  float_storage input_storage{};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto input = f32_buffer(input_storage, channel_layout::stereo, 3);
  const mix_input inputs[1] = {{&input, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code, qcore::audio::errors::kAudioFrameCountMismatch);
  EXPECT_NE(mixed.error().message.find("3 frames"), std::string::npos);
}

TEST(AudioMixer, RejectsSampleRateMismatch) {
  // 44100 and 48000 samples are not the same duration; resampling is a later
  // stage and the bus refuses rather than pretending.
  float_storage destination_storage{};
  float_storage input_storage{};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto input = f32_buffer(input_storage, channel_layout::stereo, 2, 44100);
  const mix_input inputs[1] = {{&input, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code, qcore::audio::errors::kAudioSampleRateMismatch);
}

TEST(AudioMixer, RejectsAnIntegerDestination) {
  // The bus sums f32 only, so an integer destination is refused instead of
  // being summed with an accumulator nobody defined.
  int_storage destination_storage{};
  float_storage input_storage{};
  audio_buffer destination{.format = sample_format::s16,
                           .layout = channel_layout::stereo,
                           .sample_rate = 48000,
                           .frames = 2,
                           .data = destination_storage.data(),
                           .sample_count = 4};
  const auto input = f32_buffer(input_storage, channel_layout::stereo, 2);
  const mix_input inputs[1] = {{&input, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code,
            qcore::audio::errors::kAudioUnsupportedSampleFormat);
}

TEST(AudioMixer, RejectsAnIntegerInput) {
  float_storage destination_storage{};
  int_storage input_storage{};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const audio_buffer input{.format = sample_format::s16,
                           .layout = channel_layout::stereo,
                           .sample_rate = 48000,
                           .frames = 2,
                           .data = input_storage.data(),
                           .sample_count = 4};
  const mix_input inputs[1] = {{&input, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code,
            qcore::audio::errors::kAudioUnsupportedSampleFormat);
}

TEST(AudioMixer, RejectsGainOutOfRange) {
  // Negative gain is a phase inversion dressed as a mistake; a NaN or infinite
  // gain poisons every sample it touches.
  float_storage destination_storage{};
  float_storage input_storage{};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto input = f32_buffer(input_storage, channel_layout::stereo, 2);

  for (const float gain : {-0.5F, std::numeric_limits<float>::quiet_NaN(),
                           std::numeric_limits<float>::infinity()}) {
    const mix_input inputs[1] = {{&input, gain}};
    const auto mixed = mix(destination, inputs);
    ASSERT_FALSE(mixed.has_value());
    EXPECT_EQ(mixed.error().code, qcore::audio::errors::kAudioGainOutOfRange);
  }
}

TEST(AudioMixer, RejectsNullInputBuffer) {
  float_storage destination_storage{};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const mix_input inputs[1] = {{nullptr, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code, qcore::errors::kInvalidArgument);
  EXPECT_STREQ(mixed.error().category.c_str(), qcore::audio::errors::kCategory);
  EXPECT_NE(mixed.error().message.find("no buffer"), std::string::npos);
}

TEST(AudioMixer, RejectsAnInvalidDestination) {
  float_storage destination_storage{};
  float_storage input_storage{};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 0);
  const auto input = f32_buffer(input_storage, channel_layout::stereo, 2);
  const mix_input inputs[1] = {{&input, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
}

TEST(AudioMixer, RejectsAnInvalidInputBuffer) {
  // The input's own validate() refusal is reported with the input's index in
  // front of it, so a caller with eight tracks knows which one to look at.
  float_storage destination_storage{};
  float_storage input_storage{};
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  auto input = f32_buffer(input_storage, channel_layout::stereo, 2);
  input.sample_count = 0;
  const mix_input inputs[1] = {{&input, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code, qcore::audio::errors::kAudioBufferShapeMismatch);
  EXPECT_NE(mixed.error().message.find("mix input 0"), std::string::npos);
}

TEST(AudioMixer, LeavesTheDestinationUntouchedWhenItRefuses) {
  // The first input is valid and the second is not. Every input is checked
  // before any sample is written, so the destination still holds what the
  // caller put there: a half-mixed buffer would be worse than no mix.
  float_storage destination_storage{};
  destination_storage.fill(0.5F);
  float_storage first_storage{};
  float_storage second_storage{};
  first_storage.fill(0.25F);
  second_storage.fill(0.25F);
  auto destination = f32_buffer(destination_storage, channel_layout::stereo, 2);
  const auto first = f32_buffer(first_storage, channel_layout::stereo, 2);
  const auto second = f32_buffer(second_storage, channel_layout::mono, 2);
  const mix_input inputs[2] = {{&first, 1.0F}, {&second, 1.0F}};

  const auto mixed = mix(destination, inputs);
  ASSERT_FALSE(mixed.has_value());
  EXPECT_EQ(mixed.error().code, qcore::audio::errors::kAudioLayoutMismatch);
  for (const float value : destination_storage) {
    EXPECT_FLOAT_EQ(value, 0.5F);
  }
}
