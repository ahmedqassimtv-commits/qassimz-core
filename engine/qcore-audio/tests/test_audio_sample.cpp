// qcore-audio sample format tests (audio Stage A).
//
// Every expected number below is the arithmetic in the comment beside it: the
// scale is 32768, so 16384 is 0.5 and 8192 is 0.25, and one s16 step is
// 1/32768 of full scale.
#include <gtest/gtest.h>

#include <cstdint>
#include <limits>

#include "qcore/audio/sample.hpp"

namespace {

using qcore::audio::bytes_per_sample;
using qcore::audio::f32_to_s16;
using qcore::audio::s16_to_f32;
using qcore::audio::sample_format;

}  // namespace

TEST(AudioSample, BytesPerSampleMatchesFormats) {
  EXPECT_EQ(bytes_per_sample(sample_format::f32), 4U);
  EXPECT_EQ(bytes_per_sample(sample_format::s16), 2U);
  EXPECT_EQ(bytes_per_sample(static_cast<sample_format>(2)), 0U);
}

TEST(AudioSample, S16ToF32DividesByFullScale) {
  EXPECT_FLOAT_EQ(s16_to_f32(0), 0.0F);
  // 16384 / 32768 = 0.5 exactly: the scale is a power of two.
  EXPECT_FLOAT_EQ(s16_to_f32(16384), 0.5F);
  EXPECT_FLOAT_EQ(s16_to_f32(-16384), -0.5F);
  EXPECT_FLOAT_EQ(s16_to_f32(-32768), -1.0F);
  // 32767 is one step short of full scale, not full scale itself.
  EXPECT_FLOAT_EQ(s16_to_f32(32767), 32767.0F / 32768.0F);
}

TEST(AudioSample, F32ToS16ClipsPastFullScale) {
  // The top of the range is 32767, so anything at or past +1.0 clips down and
  // anything at or past -1.0 clips up. Nothing wraps to the other end.
  EXPECT_EQ(f32_to_s16(1.5F), 32767);
  EXPECT_EQ(f32_to_s16(1.0F), 32767);
  EXPECT_EQ(f32_to_s16(-1.5F), -32768);
  EXPECT_EQ(f32_to_s16(-1.0F), -32768);
}

TEST(AudioSample, F32ToS16RoundsHalfAwayFromZero) {
  EXPECT_EQ(f32_to_s16(0.25F), 8192);
  EXPECT_EQ(f32_to_s16(-0.25F), -8192);
  // 1.5 steps of the scale round to 2, and -1.5 to -2: half away from zero,
  // not toward even, which would give 2 and -2 here but 0 and 0 for 0.5.
  EXPECT_EQ(f32_to_s16(1.5F / 32768.0F), 2);
  EXPECT_EQ(f32_to_s16(-1.5F / 32768.0F), -2);
  // 0.4 of a step rounds to no step at all.
  EXPECT_EQ(f32_to_s16(0.4F / 32768.0F), 0);
}

TEST(AudioSample, F32ToS16DefinesTheNonFiniteCases) {
  // Casting a non-finite float to an integer is undefined behaviour, so the
  // conversion defines it instead: infinities clip, NaN is silence.
  EXPECT_EQ(f32_to_s16(std::numeric_limits<float>::infinity()), 32767);
  EXPECT_EQ(f32_to_s16(-std::numeric_limits<float>::infinity()), -32768);
  EXPECT_EQ(f32_to_s16(std::numeric_limits<float>::quiet_NaN()), 0);
}

TEST(AudioSample, RoundTripKeepsEveryIntegerSample) {
  // The pair is exact for every s16 value because 32768 is a power of two. A
  // divisor of 32767 would fail the -32768 case by one step.
  for (const int value :
       {-32768, -32767, -16384, -1, 0, 1, 16384, 32766, 32767}) {
    const auto sample = static_cast<std::int16_t>(value);
    EXPECT_EQ(f32_to_s16(s16_to_f32(sample)), sample);
  }
}
