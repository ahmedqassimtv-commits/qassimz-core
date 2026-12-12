// qcore-media time base tests (ORDER 65 item 1, Stage B).
//
// Every expected number below is computed by hand in the comment above the
// assertion, from kTicksPerSecond = 254,016,000,000 and the definition of each
// function. Nothing is read back from the implementation, and no expectation
// comes from another application's output: these are this tree's numbers
// against this tree's arithmetic.
#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <string>

#include "qcore/error.hpp"
#include "qcore/media/errors.hpp"
#include "qcore/media/time.hpp"

namespace {

using qcore::media::drop_frame_mode;
using qcore::media::format_timecode;
using qcore::media::frames_to_ticks;
using qcore::media::kTicksPerSecond;
using qcore::media::nominal_fps;
using qcore::media::parse_timecode;
using qcore::media::rational_rate;
using qcore::media::ticks_to_frames;

constexpr rational_rate kRate24{24, 1};
constexpr rational_rate kRate25{25, 1};
constexpr rational_rate kRateNtsc30{30000, 1001};
constexpr rational_rate kRateNtsc60{60000, 1001};

// One frame in ticks, as exact integers:
//   24         : 254,016,000,000 / 24                     = 10,584,000,000
//   25         : 254,016,000,000 / 25                     = 10,160,640,000
//   30000/1001 : 254,016,000,000 * 1001 / 30000           =  8,475,667,200
//   60000/1001 : 254,016,000,000 * 1001 / 60000           =  4,237,833,600
constexpr std::int64_t kTicksPerFrame24 = 10584000000LL;
constexpr std::int64_t kTicksPerFrame25 = 10160640000LL;
constexpr std::int64_t kTicksPerFrameNtsc30 = 8475667200LL;
constexpr std::int64_t kTicksPerFrameNtsc60 = 4237833600LL;

// One day at a nominal rate, in frames: nominal * 60 * 60 * 24.
constexpr std::int64_t kFramesPerDay24 = 24LL * 60 * 60 * 24;

}  // namespace

TEST(MediaTime, TickRoundTripAt24) {
  // 24 fps: one frame is 10,584,000,000 ticks exactly, so frames * that value
  // is the tick count and dividing by it returns the frame.
  const std::int64_t frames[] = {0, 1, 23, 24, 1000};
  for (const std::int64_t frame : frames) {
    const auto ticks = frames_to_ticks(frame, kRate24);
    ASSERT_TRUE(ticks.has_value()) << frame;
    EXPECT_EQ(ticks.value(), frame * kTicksPerFrame24) << frame;
    const auto back = ticks_to_frames(ticks.value(), kRate24);
    ASSERT_TRUE(back.has_value()) << frame;
    EXPECT_EQ(back.value(), frame) << frame;
  }
  // One tick below the next frame boundary is still inside the current frame:
  // 24 * 10,584,000,000 - 1 = 254,015,999,999 ticks = frame 23.
  const auto inside = ticks_to_frames((24 * kTicksPerFrame24) - 1, kRate24);
  ASSERT_TRUE(inside.has_value());
  EXPECT_EQ(inside.value(), 23);
}

TEST(MediaTime, TickRoundTripAt25) {
  // 25 fps: one frame is 10,160,640,000 ticks exactly.
  const std::int64_t frames[] = {0, 1, 24, 25, 1500};
  for (const std::int64_t frame : frames) {
    const auto ticks = frames_to_ticks(frame, kRate25);
    ASSERT_TRUE(ticks.has_value()) << frame;
    EXPECT_EQ(ticks.value(), frame * kTicksPerFrame25) << frame;
    const auto back = ticks_to_frames(ticks.value(), kRate25);
    ASSERT_TRUE(back.has_value()) << frame;
    EXPECT_EQ(back.value(), frame) << frame;
  }
  // 1500 frames at 25 fps is one minute: 1500 * 10,160,640,000 =
  // 15,240,960,000,000 ticks, which is 60 * 254,016,000,000.
  EXPECT_EQ(1500 * kTicksPerFrame25, 60 * kTicksPerSecond);
}

TEST(MediaTime, TickRoundTripAtNtsc30) {
  // 30000/1001: one frame is 254,016,000,000 * 1001 / 30000 = 8,475,667,200
  // ticks exactly, because 254,016,000,000 * 1001 = 254,270,016,000,000 is
  // divisible by 30,000.
  EXPECT_EQ(254016000000LL * 1001, 254270016000000LL);
  EXPECT_EQ(254270016000000LL / 30000, kTicksPerFrameNtsc30);
  const std::int64_t frames[] = {0, 1, 2, 30, 1001};
  for (const std::int64_t frame : frames) {
    const auto ticks = frames_to_ticks(frame, kRateNtsc30);
    ASSERT_TRUE(ticks.has_value()) << frame;
    EXPECT_EQ(ticks.value(), frame * kTicksPerFrameNtsc30) << frame;
    const auto back = ticks_to_frames(ticks.value(), kRateNtsc30);
    ASSERT_TRUE(back.has_value()) << frame;
    EXPECT_EQ(back.value(), frame) << frame;
  }
  // 1001 frames of 30000/1001 take exactly 1001/30000 of a second less than
  // 33.37 s; the tick count is what carries that, with no float involved.
  EXPECT_EQ(nominal_fps(kRateNtsc30), 30);
}

TEST(MediaTime, TickRoundTripAtNtsc60) {
  // 60000/1001: one frame is 254,270,016,000,000 / 60000 = 4,237,833,600
  // ticks exactly.
  const std::int64_t frames[] = {0, 1, 2, 60, 60000};
  for (const std::int64_t frame : frames) {
    const auto ticks = frames_to_ticks(frame, kRateNtsc60);
    ASSERT_TRUE(ticks.has_value()) << frame;
    EXPECT_EQ(ticks.value(), frame * kTicksPerFrameNtsc60) << frame;
    const auto back = ticks_to_frames(ticks.value(), kRateNtsc60);
    ASSERT_TRUE(back.has_value()) << frame;
    EXPECT_EQ(back.value(), frame) << frame;
  }
  EXPECT_EQ(nominal_fps(kRateNtsc60), 60);
}

TEST(MediaTime, RejectsNonRationalRate) {
  // A rate needs two positive terms. 0/1, 24/0, -24/1 and 24/-1 are all
  // refused by both conversions, in the qcore.media category, with a message
  // that names the rate.
  const rational_rate refused[] = {rational_rate{0, 1}, rational_rate{24, 0},
                                   rational_rate{-24, 1}, rational_rate{24, -1}};
  for (const rational_rate rate : refused) {
    const auto ticks = frames_to_ticks(1, rate);
    ASSERT_FALSE(ticks.has_value()) << rate.num << "/" << rate.den;
    EXPECT_EQ(ticks.error().code, qcore::errors::kInvalidArgument);
    EXPECT_STREQ(ticks.error().category.c_str(), qcore::media::errors::kCategory);
    EXPECT_NE(ticks.error().message.find("rate"), std::string::npos);

    const auto frames = ticks_to_frames(1, rate);
    ASSERT_FALSE(frames.has_value()) << rate.num << "/" << rate.den;
    EXPECT_EQ(frames.error().code, qcore::errors::kInvalidArgument);
    EXPECT_STREQ(frames.error().category.c_str(),
                 qcore::media::errors::kCategory);
  }
}

TEST(MediaTime, FormatsDropFrameAtNtsc30) {
  // 30000/1001 drop-frame drops the frame NUMBERS 00 and 01 at the start of
  // every minute that is not a tenth minute. Hand-computed expectations:
  //   frame 0      -> 00:00:00;00   (0 / 30 = 0 s, remainder 0)
  //   frame 1799   -> 00:00:59;29   (1799 = 59*30 + 29, no drop in minute 0)
  //   frame 1800   -> 00:01:00;02   (minute 1 drops 00 and 01: 1800 + 2 = 1802
  //                                  = 60*30 + 2)
  //   frame 17982  -> 00:10:00;00   (a tenth minute: 18000 - 2*9 = 17982
  //                                  frames in ten minutes, no drop here)
  //   frame 107892 -> 01:00:00;00   (3600 s = 108000 numbers, minus 2 for each
  //                                  of the 54 non-tenth minutes = 107892)
  const struct {
    std::int64_t frames;
    const char* text;
  } cases[] = {
      {0, "00:00:00;00"},      {1799, "00:00:59;29"}, {1800, "00:01:00;02"},
      {17982, "00:10:00;00"},  {107892, "01:00:00;00"},
  };
  for (const auto& expected : cases) {
    const auto text =
        format_timecode(expected.frames, kRateNtsc30, drop_frame_mode::smpte);
    ASSERT_TRUE(text.has_value()) << expected.frames;
    EXPECT_EQ(text.value(), expected.text) << expected.frames;
  }
}

TEST(MediaTime, FormatsDropFrameAtNtsc60) {
  // 60000/1001 drop-frame drops 00..03 at the start of every non-tenth minute:
  //   frame 0     -> 00:00:00;00
  //   frame 3599  -> 00:00:59;59   (3599 = 59*60 + 59)
  //   frame 3600  -> 00:01:00;04   (minute 1 drops four numbers: 3600 + 4)
  //   frame 35964 -> 00:10:00;00   (36000 numbers - 4*9 = 35964)
  //   frame 215784 -> 01:00:00;00  (216000 - 4*54 = 215784)
  const struct {
    std::int64_t frames;
    const char* text;
  } cases[] = {
      {0, "00:00:00;00"},       {3599, "00:00:59;59"},
      {3600, "00:01:00;04"},    {35964, "00:10:00;00"},
      {215784, "01:00:00;00"},
  };
  for (const auto& expected : cases) {
    const auto text =
        format_timecode(expected.frames, kRateNtsc60, drop_frame_mode::smpte);
    ASSERT_TRUE(text.has_value()) << expected.frames;
    EXPECT_EQ(text.value(), expected.text) << expected.frames;
  }
}

TEST(MediaTime, ParsesDropFrameAtNtsc30) {
  // The inverse of the arithmetic above, and the round trip through both
  // directions. For "HH:MM:SS;FF" at 30000/1001:
  //   frames = 30*3600*HH + 30*60*MM + 30*SS + FF - 2*(minutes - minutes/10)
  //   "00:01:00;02" -> 1800 + 2 - 2*(1 - 0)       = 1800
  //   "00:10:00;00" -> 18000 + 0 - 2*(10 - 1)     = 17982
  //   "01:00:00;00" -> 108000 + 0 - 2*(60 - 6)    = 107892
  const struct {
    const char* text;
    std::int64_t frames;
  } cases[] = {
      {"00:00:00;00", 0},
      {"00:00:59;29", 1799},
      {"00:01:00;02", 1800},
      {"00:10:00;00", 17982},
      {"01:00:00;00", 107892},
  };
  for (const auto& expected : cases) {
    const auto frames =
        parse_timecode(expected.text, kRateNtsc30, drop_frame_mode::smpte);
    ASSERT_TRUE(frames.has_value()) << expected.text;
    EXPECT_EQ(frames.value(), expected.frames) << expected.text;
    const auto back = format_timecode(frames.value(), kRateNtsc30,
                                      drop_frame_mode::smpte);
    ASSERT_TRUE(back.has_value()) << expected.text;
    EXPECT_EQ(back.value(), expected.text) << expected.text;
  }
}

TEST(MediaTime, ParsesDropFrameAtNtsc60) {
  //   "00:01:00;04" -> 3600 + 4 - 4*(1 - 0)     = 3600
  //   "00:10:00;00" -> 36000 + 0 - 4*(10 - 1)   = 35964
  const struct {
    const char* text;
    std::int64_t frames;
  } cases[] = {
      {"00:00:59;59", 3599},
      {"00:01:00;04", 3600},
      {"00:10:00;00", 35964},
  };
  for (const auto& expected : cases) {
    const auto frames =
        parse_timecode(expected.text, kRateNtsc60, drop_frame_mode::smpte);
    ASSERT_TRUE(frames.has_value()) << expected.text;
    EXPECT_EQ(frames.value(), expected.frames) << expected.text;
  }
}

TEST(MediaTime, RejectsDroppedFrameNumber) {
  // At 30000/1001 the numbers 00 and 01 do not exist at the start of minute 1,
  // so both are refused; at 60000/1001 the numbers 00..03 do not exist.
  for (const char* text : {"00:01:00;00", "00:01:00;01"}) {
    const auto frames =
        parse_timecode(text, kRateNtsc30, drop_frame_mode::smpte);
    ASSERT_FALSE(frames.has_value()) << text;
    EXPECT_EQ(frames.error().code, qcore::errors::kInvalidArgument);
    EXPECT_NE(frames.error().message.find("does not exist"),
              std::string::npos)
        << text;
  }
  for (const char* text : {"00:01:00;00", "00:01:00;03"}) {
    const auto frames =
        parse_timecode(text, kRateNtsc60, drop_frame_mode::smpte);
    ASSERT_FALSE(frames.has_value()) << text;
  }
  // The same numbers are valid at a tenth minute, where nothing is dropped.
  const auto tenth = parse_timecode("00:10:00;00", kRateNtsc30,
                                    drop_frame_mode::smpte);
  ASSERT_TRUE(tenth.has_value());
  EXPECT_EQ(tenth.value(), 17982);
}

TEST(MediaTime, RejectsDropFrameOnNonNtscRate) {
  // Drop-frame numbering exists only for 30000/1001 and 60000/1001; 24 fps and
  // 25 fps are refused in both directions rather than being numbered as if
  // they were NTSC.
  const auto formatted = format_timecode(0, kRate24, drop_frame_mode::smpte);
  ASSERT_FALSE(formatted.has_value());
  EXPECT_EQ(formatted.error().code, qcore::errors::kUnsupported);
  EXPECT_STREQ(formatted.error().category.c_str(),
               qcore::media::errors::kCategory);

  const auto parsed =
      parse_timecode("00:00:00;00", kRate25, drop_frame_mode::smpte);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::errors::kUnsupported);
}

TEST(MediaTime, FormatsNonDropTimecode) {
  // Non-drop counting uses the nominal rate: 24 fps means frame 24 is one
  // second exactly, and frame 86400 would be the first frame of the next day.
  //   frame 0    -> 00:00:00:00
  //   frame 24   -> 00:00:01:00
  //   frame 1499 -> 00:01:02:11  (1499 = 62*24 + 11)
  const auto at_zero = format_timecode(0, kRate24, drop_frame_mode::none);
  ASSERT_TRUE(at_zero.has_value());
  EXPECT_EQ(at_zero.value(), "00:00:00:00");

  const auto at_one_second =
      format_timecode(24, kRate24, drop_frame_mode::none);
  ASSERT_TRUE(at_one_second.has_value());
  EXPECT_EQ(at_one_second.value(), "00:00:01:00");

  const auto mid = format_timecode(1499, kRate24, drop_frame_mode::none);
  ASSERT_TRUE(mid.has_value());
  EXPECT_EQ(mid.value(), "00:01:02:11");

  // 25 fps: 1500 frames is exactly one minute.
  const auto at_minute =
      format_timecode(1500, kRate25, drop_frame_mode::none);
  ASSERT_TRUE(at_minute.has_value());
  EXPECT_EQ(at_minute.value(), "00:01:00:00");
}

TEST(MediaTime, ParsesNonDropTimecode) {
  //   "00:00:01:00" at 24 -> 24
  //   "00:01:02:11" at 24 -> 62*24 + 11 = 1499
  //   "01:00:00:00" at 25 -> 25*3600     = 90000
  const struct {
    const char* text;
    std::int64_t frames;
  } cases[] = {
      {"00:00:01:00", 24},
      {"00:01:02:11", 1499},
  };
  for (const auto& expected : cases) {
    const auto frames =
        parse_timecode(expected.text, kRate24, drop_frame_mode::none);
    ASSERT_TRUE(frames.has_value()) << expected.text;
    EXPECT_EQ(frames.value(), expected.frames) << expected.text;
  }
  const auto hour = parse_timecode("01:00:00:00", kRate25, drop_frame_mode::none);
  ASSERT_TRUE(hour.has_value());
  EXPECT_EQ(hour.value(), 90000);
}

TEST(MediaTime, RejectsMalformedTimecode) {
  // A timecode is exactly HH:MM:SS<sep>FF with decimal digits, a 24-hour
  // clock, and a separator that matches the requested mode.
  for (const char* text : {"", "00:00:00", "00:00:00:000", "00:00:0a:00",
                           "0:00:00:00", "00-00-00-00"}) {
    const auto frames =
        parse_timecode(text, kRate24, drop_frame_mode::none);
    ASSERT_FALSE(frames.has_value()) << text;
    EXPECT_EQ(frames.error().code, qcore::errors::kInvalidArgument);
  }
  // Field ranges: frames below the nominal rate, seconds and minutes below 60,
  // hours below 24.
  for (const char* text : {"00:00:00:24", "00:00:60:00", "00:60:00:00",
                           "24:00:00:00"}) {
    const auto frames =
        parse_timecode(text, kRate24, drop_frame_mode::none);
    ASSERT_FALSE(frames.has_value()) << text;
  }
  // The separator has to match the mode: ';' is drop-frame only, ':' is
  // non-drop only.
  const auto wrong_drop =
      parse_timecode("00:00:00:00", kRateNtsc30, drop_frame_mode::smpte);
  ASSERT_FALSE(wrong_drop.has_value());
  const auto wrong_none =
      parse_timecode("00:00:00;00", kRateNtsc30, drop_frame_mode::none);
  ASSERT_FALSE(wrong_none.has_value());
}

TEST(MediaTime, RejectsNegativeFrames) {
  // A negative frame number has no timecode in this tree: the function refuses
  // it rather than printing a sign convention nobody reads back.
  const auto text = format_timecode(-1, kRate24, drop_frame_mode::none);
  ASSERT_FALSE(text.has_value());
  EXPECT_EQ(text.error().code, qcore::errors::kInvalidArgument);
  EXPECT_STREQ(text.error().category.c_str(), qcore::media::errors::kCategory);
}

TEST(MediaTime, RejectsTimecodePastOneDay) {
  // One day at 24 fps is 24*60*60*24 = 86,400 frames; frame 86,400 is the
  // first frame of the next day and is refused, frame 86,399 is 23:59:59:23.
  const auto last = format_timecode(kFramesPerDay24 - 1, kRate24,
                                    drop_frame_mode::none);
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last.value(), "23:59:59:23");

  const auto past =
      format_timecode(kFramesPerDay24, kRate24, drop_frame_mode::none);
  ASSERT_FALSE(past.has_value());
  EXPECT_EQ(past.error().code, qcore::errors::kInvalidArgument);
}

TEST(MediaTime, RejectsTickOverflow) {
  // 9,223,372,036,854,775,807 frames at 24 fps is 9.7e28 ticks, which does not
  // fit in int64: the conversion refuses instead of wrapping.
  const auto ticks = frames_to_ticks(std::numeric_limits<std::int64_t>::max(),
                                     kRate24);
  ASSERT_FALSE(ticks.has_value());
  EXPECT_EQ(ticks.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(ticks.error().message.find("overflow"), std::string::npos);

  // A frame count just below the limit still converts exactly:
  // 871,441,000 * 10,584,000,000 = 9,223,331,544,000,000,000 ticks, which is
  // below 9,223,372,036,854,775,807.
  const auto fits = frames_to_ticks(871441000LL, kRate24);
  ASSERT_TRUE(fits.has_value());
  EXPECT_EQ(fits.value(), 871441000LL * kTicksPerFrame24);
}

TEST(MediaTime, ConvertsLongTimelinesExactly) {
  // 60000/1001: one frame is 4,237,833,600 ticks, so 36,273 frames are
  // 36,273 * 4,237,833,600 = 153,718,938,172,800 ticks and 36,274 frames are
  // 153,723,176,006,400. 36,274 frames is 605.1712 s, which is 10 minutes
  // 5.17 seconds: a ten-minute clip at 59.94 has to convert, and it used to
  // be the first frame that overflowed the remainder multiply.
  const auto before = frames_to_ticks(36273, kRateNtsc60);
  ASSERT_TRUE(before.has_value());
  EXPECT_EQ(before.value(), 153718938172800LL);
  const auto boundary = frames_to_ticks(36274, kRateNtsc60);
  ASSERT_TRUE(boundary.has_value());
  EXPECT_EQ(boundary.value(), 153723176006400LL);

  // The same boundary read back: 153,718,938,172,800 ticks is frame 36,273 and
  // 153,723,176,006,400 is frame 36,274, both exactly.
  const auto back_before = ticks_to_frames(153718938172800LL, kRateNtsc60);
  ASSERT_TRUE(back_before.has_value());
  EXPECT_EQ(back_before.value(), 36273LL);
  const auto back_boundary = ticks_to_frames(153723176006400LL, kRateNtsc60);
  ASSERT_TRUE(back_boundary.has_value());
  EXPECT_EQ(back_boundary.value(), 36274LL);

  // An hour of 59.94 is 216,000 frames = 216,000 * 4,237,833,600 =
  // 915,372,057,600,000 ticks, which is 3,603.6 s and not 3,600 s.
  const auto hour = frames_to_ticks(216000, kRateNtsc60);
  ASSERT_TRUE(hour.has_value());
  EXPECT_EQ(hour.value(), 915372057600000LL);
  const auto hour_back = ticks_to_frames(915372057600000LL, kRateNtsc60);
  ASSERT_TRUE(hour_back.has_value());
  EXPECT_EQ(hour_back.value(), 216000LL);

  // A negative count converts by magnitude, so the sign is exact too.
  const auto negative = frames_to_ticks(-36274, kRateNtsc60);
  ASSERT_TRUE(negative.has_value());
  EXPECT_EQ(negative.value(), -153723176006400LL);

  // The first frame count whose ticks no longer fit in int64 is 2,176,435,630:
  // 2,176,435,629 * 4,237,833,600 = 9,223,372,036,813,334,400 is still below
  // 9,223,372,036,854,775,807, and the next one is past it. That is refused,
  // not wrapped.
  const auto last = frames_to_ticks(2176435629LL, kRateNtsc60);
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last.value(), 9223372036813334400LL);
  const auto past = frames_to_ticks(2176435630LL, kRateNtsc60);
  ASSERT_FALSE(past.has_value());
  EXPECT_EQ(past.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(past.error().message.find("overflow"), std::string::npos);
}

TEST(MediaTime, SentinelMinusOneHundredHoursRoundTrips) {
  // Premiere's "no value" sentinel is -100 hours of ticks:
  // -100 * 3600 * 254,016,000,000 = -91,445,760,000,000,000.
  constexpr std::int64_t kSentinelTicks = -91445760000000000LL;
  // At 24 fps that is a whole number of frames, -8,640,000, so the pair is
  // exact in both directions.
  const auto frames = ticks_to_frames(kSentinelTicks, kRate24);
  ASSERT_TRUE(frames.has_value());
  EXPECT_EQ(frames.value(), -8640000LL);
  const auto back = frames_to_ticks(frames.value(), kRate24);
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back.value(), kSentinelTicks);
  // At 60000/1001 it is not a whole number of frames (-21,578,421.6...), so the
  // conversion truncates toward zero by less than one frame and still refuses
  // nothing: the tick count is inside int64 either way.
  const auto ntsc_frames = ticks_to_frames(kSentinelTicks, kRateNtsc60);
  ASSERT_TRUE(ntsc_frames.has_value());
  EXPECT_EQ(ntsc_frames.value(), -21578421LL);
}
