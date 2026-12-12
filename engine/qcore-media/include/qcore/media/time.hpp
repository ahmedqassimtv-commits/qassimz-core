// qcore::media::time — the tree's single time base: an integer tick count, a
// rational frame rate, the frame/ticks conversion pair, and one timecode
// format/parse pair with drop-frame arithmetic (ORDER 65 item 1, Stage B).
//
// docs/ORDER-65.md section 4.5 makes this the only definition: a position is
// int64 ticks, a rate is rational_rate{num, den} and never a float, and a
// timecode string is a formatting decision at the edge that is never stored.
// No codec, no GPU, no file I/O, no JSON in this module.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "qcore/media/errors.hpp"
#include "qcore/result.hpp"

namespace qcore::media {

// The tick base: 254,016,000,000 ticks per second.
//
// Provenance: this constant was defined in
// engine/qcore-interchange/include/qcore/interchange/model.hpp, where it is
// documented as the .prproj and .fcproj tick base; that header now re-exports
// this name, so the tree holds one definition. The value is divisible so that
// one frame is a whole number of ticks at 24, 25, 30, 24000/1001, 30000/1001
// and 60000/1001 (10584000000, 10160640000, 8467200000, 10594584000,
// 8475667200 and 4237833600 ticks per frame respectively), which is why the
// frame/ticks pair round-trips exactly at every rate this tree reads. The
// arithmetic is asserted in tests/test_media_time.cpp.
inline constexpr std::int64_t kTicksPerSecond = 254016000000LL;

// A frame rate as an exact ratio. `num` frames per `den` seconds: 24/1, 25/1,
// 30000/1001, 60000/1001. Both terms must be positive; see is_valid_rate.
struct rational_rate {
  std::int64_t num = 24;
  std::int64_t den = 1;

  bool operator==(const rational_rate& other) const = default;
};

// A rate is usable when both terms are positive. Zero or negative terms have
// no meaning as a frame rate and are refused by every function below rather
// than silently converted into something.
[[nodiscard]] constexpr bool is_valid_rate(rational_rate rate) noexcept {
  return rate.num > 0 && rate.den > 0;
}

// The nominal integer rate a timecode counts in: 24 for 24/1, 30 for
// 30000/1001, 60 for 60000/1001 (the ratio rounded to the nearest integer,
// ties upward). Returns 0 for an invalid rate.
[[nodiscard]] constexpr std::int64_t nominal_fps(rational_rate rate) noexcept {
  if (!is_valid_rate(rate)) {
    return 0;
  }
  return (rate.num + (rate.den / 2)) / rate.den;
}

// Whether a timecode string uses drop-frame counting. Drop-frame numbering
// exists only for the two NTSC rates above; it drops frame *numbers*, never
// frames, so the count of frames stays exact.
enum class drop_frame_mode : std::uint8_t {
  none = 0,
  smpte = 1,
};

// Frames to ticks: (frames * kTicksPerSecond * den) / num, truncated toward
// zero. Exact whenever num divides kTicksPerSecond * den, which holds for
// every rate named in kTicksPerSecond's comment. The fraction is reduced by
// the factors num shares with kTicksPerSecond * den and the product is taken
// in 128 bits, so a long timeline converts exactly: the only refusal is a tick
// count that does not fit in int64 (about 1.15 years at 60000/1001), and an
// invalid rate.
[[nodiscard]] result<std::int64_t> frames_to_ticks(std::int64_t frames,
                                                   rational_rate rate);

// Ticks to frames: (ticks * num) / (kTicksPerSecond * den), truncated toward
// zero, so the pair is exact at the rates above and a position inside a frame
// stays inside it. Reduced and multiplied the same way, and refused only when
// the frame count does not fit in int64.
[[nodiscard]] result<std::int64_t> ticks_to_frames(std::int64_t ticks,
                                                   rational_rate rate);

// Frame number to timecode: "HH:MM:SS:FF" in non-drop mode and
// "HH:MM:SS;FF" in drop-frame mode, two digits per field, 24-hour clock.
// Refuses a negative frame number, a frame number at or past 24 hours at this
// rate, an invalid rate, and drop-frame mode on any rate but 30000/1001 and
// 60000/1001.
[[nodiscard]] result<std::string> format_timecode(std::int64_t frames,
                                                  rational_rate rate,
                                                  drop_frame_mode mode);

// Timecode to frame number, the exact inverse of format_timecode. The
// separator before the frame field must match the requested mode (':' for
// non-drop, ';' for drop-frame). Refuses a malformed string, a field out of
// range, and a frame number that drop-frame counting never numbers (for
// example 00:01:00;00 at 30000/1001: the first two numbers of every minute
// are skipped except every tenth minute).
[[nodiscard]] result<std::int64_t> parse_timecode(std::string_view text,
                                                  rational_rate rate,
                                                  drop_frame_mode mode);

}  // namespace qcore::media
