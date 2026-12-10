// qcore::video::errors — the video engine's error codes (block 14001-14099,
// category "qcore.video"). Pure C++20 public header: no platform header, no
// container, no decoder, no GPU surface, no file I/O.
//
// A code is allocated once and never renumbered; match on category and code
// together. The block is declared in the table in docs/ENGINE_API.md section 2
// and in the manifest of .github/scripts/check_error_code_blocks.py, which is
// what makes it a partition rather than a claim.
//
// The frame descriptor is not re-validated here. qcore::media::validate is the
// tree's one frame-descriptor check, and this module calls it rather than
// keeping a second opinion: a descriptor it refuses is reported as
// kVideoFrameShapeRefused with the media message kept in the text, so a log
// line still says which field was wrong.
#pragma once

namespace qcore::video::errors {

// The category string every qcore::video error carries.
inline constexpr const char* kCategory = "qcore.video";

// A request whose frame rate is not a usable ratio (both terms positive), so
// there is no timestamp to give the frame it asks for.
inline constexpr int kVideoInvalidRate = 14001;

// A request for a negative frame number. A sequence's frames are numbered from
// zero; a negative number is a caller's arithmetic escaping, not a frame.
inline constexpr int kVideoInvalidFrameNumber = 14002;

// A shape this module will not hold: qcore::media::validate refused the
// descriptor the shape produces, or the byte count does not fit in size_t.
inline constexpr int kVideoFrameShapeRefused = 14003;

// A frame larger than kMaxFrameBytes. Refused from the arithmetic, before the
// allocation, so a mistaken width cannot become a bad_alloc.
inline constexpr int kVideoFrameTooLarge = 14004;

// A frame larger than a cache's whole budget. The cache refuses it and evicts
// nothing: an impossible insert must not empty a cache that was in use.
inline constexpr int kVideoFrameTooLargeForCache = 14005;

// A second request for a frame this scheduler still holds, or a second request
// carrying an id it still holds.
inline constexpr int kVideoDuplicateRequest = 14006;

// A response delivered for a request id that is not outstanding: never
// submitted, already delivered, or already taken.
inline constexpr int kVideoUnknownRequest = 14007;

// A response that does not answer the request it names: another frame number,
// or an image whose format or shape is not the one that was asked for.
inline constexpr int kVideoResponseMismatch = 14008;

// A response whose presentation timestamp is not the frame's timestamp at the
// request's rate. The scheduler computes the timestamp itself, so a worker
// reporting a different one is a fault to surface, not a value to trust.
inline constexpr int kVideoTimestampMismatch = 14009;

// A submit() past kMaxPendingRequests. The queue is bounded so a producer
// cannot grow it without limit.
inline constexpr int kVideoPendingLimitReached = 14010;

// A request for another sequence while this scheduler still holds work for
// one, or a response naming another sequence. One scheduler serves one
// sequence, which is what gives "the next frame" a single meaning.
inline constexpr int kVideoSequenceMismatch = 14011;

// A scheduler_options value that cannot describe a working scheduler: a
// max_in_flight or max_pending of zero. A scheduler that can never hand out
// work is a misconfiguration, not a mode, and a silent one is worse than an
// error.
inline constexpr int kVideoInvalidSchedulerOptions = 14012;

// A backend that will not take a request: it has already ended or failed, or it
// is not accepting work right now. The request stays the driver's problem, and
// the driver reports this rather than handing it to a backend that has said no.
inline constexpr int kVideoBackendRefused = 14013;

// A backend that reported ended while requests it was given are still
// unanswered. Taking the end at its word would hand the caller a truncated
// sequence, so it is an error, not an end.
inline constexpr int kVideoBackendEndedEarly = 14014;

// A backend that stopped without reporting ended or failed: it accepts no more
// work and has left requests unanswered. The seam requires a terminal state, so
// this is a broken contract, and the driver says so instead of polling on.
inline constexpr int kVideoBackendStalled = 14015;

// A backend that reported failed. The driver's message carries the backend's
// own code and text, so a log line names what the decoder said rather than
// only that something went wrong.
inline constexpr int kVideoBackendFailed = 14016;

// A buffer a pool cannot hold: it does not fit the pool's byte budget with what
// is already live, or the pool already holds its maximum number of buffers. The
// pool is unchanged when it refuses.
inline constexpr int kVideoPoolBudgetExhausted = 14017;

// An allocation this module could not satisfy while growing one of its own
// queues. Converted from std::bad_alloc at the API boundary, as qcore-image
// does (kImageAllocationFailed 4011), because no exception crosses a public
// surface and a noexcept that can terminate is worse than no noexcept at all.
inline constexpr int kVideoAllocationFailed = 14018;

}  // namespace qcore::video::errors
