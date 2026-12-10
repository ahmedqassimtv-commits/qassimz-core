// qcore::video::frame_request and frame_response — the pair the host and the
// worker speak when one of them needs a frame (video Stage A).
//
// The shape of the exchange is deliberately dull: the host names a sequence,
// a frame, the rate that frame is numbered at, and the shape it wants back;
// the worker answers with the same three identities, the frame's presentation
// time in ticks, and the pixels. No JSON, no envelope, no thread: this is the
// value pair a bridge message or an IPC envelope would carry, and Stage A
// keeps it a value so the scheduler can be tested without either.
//
// Time is qcore::media::time, the tree's single time base: a position is
// int64 ticks at kTicksPerSecond, a rate is rational_rate, and the frame's
// timestamp is frames_to_ticks at the request's rate. Nothing here formats a
// timecode or stores one; that is an edge decision media already owns.
#pragma once

#include <cstdint>
#include <memory>

#include "qcore/media/time.hpp"
#include "qcore/result.hpp"
#include "qcore/video/frame.hpp"

namespace qcore::video {

// One frame, asked for. `request_id` is the caller's correlation id and must be
// unique among the requests a scheduler holds; `frame_number` is presentation
// order within the sequence, numbered from zero.
struct frame_request {
  std::uint64_t request_id = 0;
  std::uint64_t sequence_id = 0;
  std::int64_t frame_number = 0;
  media::rational_rate rate{};
  media::pixel_format format = media::pixel_format::rgba8;
  frame_shape shape{};

  bool operator==(const frame_request& other) const = default;
};

// One frame, answered. `image` is null only on a refusal, which the scheduler
// reports as an error rather than as a response; `presentation_ticks` is the
// frame's position on the sequence's timeline, computed by ticks_for_frame()
// from the frame number and the rate.
//
// The image is std::shared_ptr<const frame>: a response is a hand-off, and a
// frame that has been handed off has more than one holder (the scheduler's
// cache, the ready queue, the consumer), so the pixels are read-only from the
// moment the frame is answered. A producer fills the frame through
// frame::mutable_bytes() while it still owns it, then converts on the way in.
struct frame_response {
  std::uint64_t request_id = 0;
  std::uint64_t sequence_id = 0;
  std::int64_t frame_number = 0;
  std::int64_t presentation_ticks = 0;
  std::shared_ptr<const frame> image;
};

// Checks that a request can be answered: a usable rate (both terms positive), a
// frame number of zero or more, a non-zero request id, and a shape that
// qcore::media::validate accepts. Refuses in that order, so a caller fixing one
// thing at a time sees the first thing that is wrong.
[[nodiscard]] result<void> validate(const frame_request& request);

// The frame's presentation time in ticks at the given rate, which is
// media::frames_to_ticks with this module's refusals in front of it: an invalid
// rate is kVideoInvalidRate, a negative frame number is
// kVideoInvalidFrameNumber, and a conversion that leaves int64 is
// kVideoInvalidFrameNumber with the media message kept in the text.
[[nodiscard]] result<std::int64_t> ticks_for_frame(std::int64_t frame_number,
                                                   media::rational_rate rate);

// The response a worker builds for a request: the request's three identities,
// the timestamp computed here rather than taken from the caller, and the image.
// Refuses a null image (the common kInvalidArgument) and an image whose format
// or shape is not the one the request asked for (kVideoResponseMismatch), so a
// wrong frame cannot enter a pipeline through the honest path.
[[nodiscard]] result<frame_response> make_response(
    const frame_request& request, std::shared_ptr<const frame> image);

}  // namespace qcore::video
