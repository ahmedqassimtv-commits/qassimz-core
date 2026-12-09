// qcore::media time base implementation (ORDER 65 item 1, Stage B).
// Integer arithmetic only: no float appears in this file, so no rate loses
// precision on the way through a conversion.
#include "qcore/media/time.hpp"

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::media {
namespace {

constexpr std::int64_t kSecondsPerMinute = 60;
constexpr std::int64_t kSecondsPerHour = 3600;
constexpr std::int64_t kHoursPerDay = 24;
constexpr std::int64_t kMinutesPerDropFrameBlock = 10;
constexpr std::size_t kTimecodeLength = 11;
constexpr std::size_t kSeparatorOffset = 8;
constexpr std::size_t kFrameFieldOffset = 9;
constexpr std::uint64_t kInt64PositiveLimit = (std::uint64_t{1} << 63U) - 1U;
constexpr std::uint64_t kInt64NegativeLimit = std::uint64_t{1} << 63U;

// |value| without the overflow that -INT64_MIN would cause.
[[nodiscard]] constexpr std::uint64_t magnitude(std::int64_t value) noexcept {
  if (value >= 0) {
    return static_cast<std::uint64_t>(value);
  }
  return static_cast<std::uint64_t>(-(value + 1)) + 1U;
}

// a * b, or false when the product does not fit in int64.
[[nodiscard]] bool checked_mul(std::int64_t a, std::int64_t b,
                               std::int64_t* out) noexcept {
  const std::uint64_t left = magnitude(a);
  const std::uint64_t right = magnitude(b);
  const bool negative = (a < 0) != (b < 0);
  const std::uint64_t limit =
      negative ? kInt64NegativeLimit : kInt64PositiveLimit;
  if (left != 0U && right > limit / left) {
    return false;
  }
  const std::uint64_t product = left * right;
  if (!negative) {
    *out = static_cast<std::int64_t>(product);
    return true;
  }
  if (product == kInt64NegativeLimit) {
    *out = std::numeric_limits<std::int64_t>::min();
    return true;
  }
  *out = -static_cast<std::int64_t>(product);
  return true;
}

// a + b, or false when the sum does not fit in int64.
[[nodiscard]] bool checked_add(std::int64_t a, std::int64_t b,
                               std::int64_t* out) noexcept {
  if (b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) {
    return false;
  }
  if (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b) {
    return false;
  }
  *out = a + b;
  return true;
}

[[nodiscard]] result<std::int64_t> rate_refused(rational_rate rate) {
  return result<std::int64_t>::err(detail::media_error(
      errors::kInvalidArgument,
      "rate is not rational: num=" + std::to_string(rate.num) +
          " den=" + std::to_string(rate.den)));
}

[[nodiscard]] result<std::int64_t> value_refused(int code,
                                                 std::string message) {
  return result<std::int64_t>::err(detail::media_error(code, std::move(message)));
}

[[nodiscard]] result<std::string> text_refused(int code, std::string message) {
  return result<std::string>::err(detail::media_error(code, std::move(message)));
}

// The two rates that have a drop-frame numbering, with their nominal rate and
// the number of frame numbers dropped at the start of each minute.
struct drop_frame_rule {
  std::int64_t nominal = 0;
  std::int64_t dropped_per_minute = 0;
};

[[nodiscard]] bool drop_frame_rule_for(rational_rate rate,
                                       drop_frame_rule* out) noexcept {
  if (rate.num == 30000 && rate.den == 1001) {
    *out = drop_frame_rule{30, 2};
    return true;
  }
  if (rate.num == 60000 && rate.den == 1001) {
    *out = drop_frame_rule{60, 4};
    return true;
  }
  return false;
}

[[nodiscard]] bool is_drop_frame(drop_frame_mode mode) noexcept {
  return mode == drop_frame_mode::smpte;
}

[[nodiscard]] char separator_for(drop_frame_mode mode) noexcept {
  return is_drop_frame(mode) ? ';' : ':';
}

void append_two_digits(std::int64_t value, std::string* out) {
  out->push_back(static_cast<char>('0' + static_cast<char>(value / 10)));
  out->push_back(static_cast<char>('0' + static_cast<char>(value % 10)));
}

[[nodiscard]] bool read_two_digits(std::string_view text, std::size_t offset,
                                   std::int64_t* out) {
  const char high = text[offset];
  const char low = text[offset + 1];
  if (high < '0' || high > '9' || low < '0' || low > '9') {
    return false;
  }
  *out = (static_cast<std::int64_t>(high - '0') * 10) +
         static_cast<std::int64_t>(low - '0');
  return true;
}

}  // namespace

result<std::int64_t> frames_to_ticks(std::int64_t frames,
                                     rational_rate rate) {
  if (!is_valid_rate(rate)) {
    return rate_refused(rate);
  }
  // (frames * kTicksPerSecond * den) / num, evaluated as
  //   whole * scale + (remainder * scale) / num   with frames = whole*num + remainder
  // so that a large frame count does not overflow on the way.
  std::int64_t scale = 0;
  if (!checked_mul(kTicksPerSecond, rate.den, &scale)) {
    return value_refused(errors::kInvalidArgument,
                         "ticks per frame overflow the 64-bit tick range: rate den=" +
                             std::to_string(rate.den));
  }
  const std::int64_t whole = frames / rate.num;
  const std::int64_t remainder = frames % rate.num;
  std::int64_t high = 0;
  std::int64_t low_scaled = 0;
  if (!checked_mul(whole, scale, &high) ||
      !checked_mul(remainder, scale, &low_scaled)) {
    return value_refused(
        errors::kInvalidArgument,
        "frame count " + std::to_string(frames) +
            " overflows the 64-bit tick range at rate num=" +
            std::to_string(rate.num) + " den=" + std::to_string(rate.den));
  }
  std::int64_t ticks = 0;
  if (!checked_add(high, low_scaled / rate.num, &ticks)) {
    return value_refused(errors::kInvalidArgument,
                         "frame count " + std::to_string(frames) +
                             " overflows the 64-bit tick range");
  }
  return result<std::int64_t>::ok(ticks);
}

result<std::int64_t> ticks_to_frames(std::int64_t ticks,
                                     rational_rate rate) {
  if (!is_valid_rate(rate)) {
    return rate_refused(rate);
  }
  // (ticks * num) / (kTicksPerSecond * den), evaluated the same way with
  // ticks = whole * scale + remainder, so a long sequence does not overflow.
  std::int64_t scale = 0;
  if (!checked_mul(kTicksPerSecond, rate.den, &scale)) {
    return value_refused(errors::kInvalidArgument,
                         "ticks per frame overflow the 64-bit tick range: rate den=" +
                             std::to_string(rate.den));
  }
  const std::int64_t whole = ticks / scale;
  const std::int64_t remainder = ticks % scale;
  std::int64_t high = 0;
  std::int64_t low_scaled = 0;
  if (!checked_mul(whole, rate.num, &high) ||
      !checked_mul(remainder, rate.num, &low_scaled)) {
    return value_refused(
        errors::kInvalidArgument,
        "tick count " + std::to_string(ticks) +
            " overflows the 64-bit frame range at rate num=" +
            std::to_string(rate.num) + " den=" + std::to_string(rate.den));
  }
  std::int64_t frames = 0;
  if (!checked_add(high, low_scaled / scale, &frames)) {
    return value_refused(errors::kInvalidArgument,
                         "tick count " + std::to_string(ticks) +
                             " overflows the 64-bit frame range");
  }
  return result<std::int64_t>::ok(frames);
}

result<std::string> format_timecode(std::int64_t frames, rational_rate rate,
                                    drop_frame_mode mode) {
  if (!is_valid_rate(rate)) {
    return text_refused(errors::kInvalidArgument,
                        "rate is not rational: num=" + std::to_string(rate.num) +
                            " den=" + std::to_string(rate.den));
  }
  if (frames < 0) {
    return text_refused(errors::kInvalidArgument,
                        "frame number is negative: " + std::to_string(frames));
  }
  const std::int64_t nominal = nominal_fps(rate);
  if (nominal <= 0) {
    return text_refused(errors::kUnsupported,
                        "rate has no nominal frame rate: num=" +
                            std::to_string(rate.num) + " den=" +
                            std::to_string(rate.den));
  }
  const std::int64_t frames_per_day = nominal * kSecondsPerHour * kHoursPerDay;
  if (frames >= frames_per_day) {
    return text_refused(
        errors::kInvalidArgument,
        "frame number " + std::to_string(frames) +
            " is at or past one 24-hour day at " + std::to_string(nominal) +
            " fps (" + std::to_string(frames_per_day) + " frames)");
  }

  // The number the fields are read off: the frame count itself in non-drop
  // mode, and the frame count plus the numbers drop-frame counting skipped in
  // drop-frame mode.
  std::int64_t numbered = frames;
  if (is_drop_frame(mode)) {
    drop_frame_rule rule{};
    if (!drop_frame_rule_for(rate, &rule)) {
      return text_refused(
          errors::kUnsupported,
          "drop-frame timecode is defined only for 30000/1001 and 60000/1001; rate is num=" +
              std::to_string(rate.num) + " den=" + std::to_string(rate.den));
    }
    // Every minute drops `dropped_per_minute` numbers, except every tenth
    // minute, so a ten-minute block holds nominal*600 - 9*dropped frames.
    const std::int64_t frames_per_minute =
        (nominal * kSecondsPerMinute) - rule.dropped_per_minute;
    const std::int64_t frames_per_block =
        (nominal * kSecondsPerMinute * kMinutesPerDropFrameBlock) -
        (9 * rule.dropped_per_minute);
    const std::int64_t blocks = frames / frames_per_block;
    const std::int64_t within_block = frames % frames_per_block;
    numbered = frames + (9 * rule.dropped_per_minute * blocks);
    if (within_block > rule.dropped_per_minute) {
      numbered += rule.dropped_per_minute *
                  ((within_block - rule.dropped_per_minute) /
                   frames_per_minute);
    }
  }

  const std::int64_t ff = numbered % nominal;
  const std::int64_t total_seconds = numbered / nominal;
  const std::int64_t ss = total_seconds % kSecondsPerMinute;
  const std::int64_t total_minutes = total_seconds / kSecondsPerMinute;
  const std::int64_t mm = total_minutes % kSecondsPerMinute;
  const std::int64_t hh = total_minutes / kSecondsPerMinute;

  std::string text;
  text.reserve(kTimecodeLength);
  append_two_digits(hh, &text);
  text.push_back(':');
  append_two_digits(mm, &text);
  text.push_back(':');
  append_two_digits(ss, &text);
  text.push_back(separator_for(mode));
  append_two_digits(ff, &text);
  return result<std::string>::ok(std::move(text));
}

result<std::int64_t> parse_timecode(std::string_view text, rational_rate rate,
                                    drop_frame_mode mode) {
  if (!is_valid_rate(rate)) {
    return value_refused(errors::kInvalidArgument,
                         "rate is not rational: num=" + std::to_string(rate.num) +
                             " den=" + std::to_string(rate.den));
  }
  const std::int64_t nominal = nominal_fps(rate);
  if (nominal <= 0) {
    return value_refused(errors::kUnsupported,
                         "rate has no nominal frame rate: num=" +
                             std::to_string(rate.num) + " den=" +
                             std::to_string(rate.den));
  }
  if (text.size() != kTimecodeLength || text[2] != ':' || text[5] != ':') {
    return value_refused(errors::kInvalidArgument,
                         "timecode must be HH:MM:SS:FF: '" + std::string(text) +
                             "'");
  }
  if (text[kSeparatorOffset] != separator_for(mode)) {
    return value_refused(
        errors::kInvalidArgument,
        std::string(is_drop_frame(mode) ? "drop-frame" : "non-drop") +
            " timecode must separate the frame field with '" +
            std::string(1, separator_for(mode)) + "': '" + std::string(text) +
            "'");
  }
  // Drop-frame mode needs one of the two NTSC rates; look the rule up once.
  drop_frame_rule rule{};
  if (is_drop_frame(mode) && !drop_frame_rule_for(rate, &rule)) {
    return value_refused(
        errors::kUnsupported,
        "drop-frame timecode is defined only for 30000/1001 and 60000/1001; rate is num=" +
            std::to_string(rate.num) + " den=" + std::to_string(rate.den));
  }

  std::int64_t hh = 0;
  std::int64_t mm = 0;
  std::int64_t ss = 0;
  std::int64_t ff = 0;
  if (!read_two_digits(text, 0, &hh) || !read_two_digits(text, 3, &mm) ||
      !read_two_digits(text, 6, &ss) ||
      !read_two_digits(text, kFrameFieldOffset, &ff)) {
    return value_refused(errors::kInvalidArgument,
                         "timecode field is not two decimal digits: '" +
                             std::string(text) + "'");
  }
  if (hh >= kHoursPerDay || mm >= kSecondsPerMinute ||
      ss >= kSecondsPerMinute || ff >= nominal) {
    return value_refused(
        errors::kInvalidArgument,
        "timecode field out of range for " + std::to_string(nominal) +
            " fps (24-hour clock, frames below " + std::to_string(nominal) +
            "): '" + std::string(text) + "'");
  }

  const std::int64_t total_minutes = (hh * kSecondsPerMinute) + mm;
  if (is_drop_frame(mode)) {
    // At the start of every minute that is not a tenth minute, the first
    // `dropped_per_minute` numbers do not exist.
    if (ss == 0 && (total_minutes % kMinutesPerDropFrameBlock) != 0 &&
        ff < rule.dropped_per_minute) {
      return value_refused(
          errors::kInvalidArgument,
          "frame number " + std::to_string(ff) +
              " does not exist at the start of minute " +
              std::to_string(total_minutes) +
              " in drop-frame counting: '" + std::string(text) + "'");
    }
  }

  std::int64_t frames = (nominal * kSecondsPerHour * hh) +
                        (nominal * kSecondsPerMinute * mm) +
                        (nominal * ss) + ff;
  if (is_drop_frame(mode)) {
    frames -= rule.dropped_per_minute *
              (total_minutes - (total_minutes / kMinutesPerDropFrameBlock));
  }
  if (frames < 0) {
    return value_refused(errors::kInvalidArgument,
                         "timecode resolves to a negative frame number: '" +
                             std::string(text) + "'");
  }
  return result<std::int64_t>::ok(frames);
}

}  // namespace qcore::media
