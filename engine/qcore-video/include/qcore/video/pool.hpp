// qcore::video::frame_pool — decoder buffers that are reused instead of
// remapped (video Stage C).
//
// Why this exists, in the numbers that put it on the plan: allocating a fresh
// frame and touching it at 4K costs 6.6 ms per frame on one core of an EPYC
// 9655, twenty-eight times the zero fill it also pays for, and 16% of a 24 fps
// budget on its own (REG-193, measured). Almost all of that is the kernel
// mapping pages and the first write faulting them in. A pool keeps the pages
// and the mapping, so the second frame of a given shape costs a lookup.
//
// The rules, in full, because a pool whose rule is "keep some buffers" is a
// pool whose behaviour depends on which test ran first:
//
//   1. A buffer is keyed by its exact layout: format, width, height and stride
//      (zero meaning packed). Two shapes are two kinds of buffer, because a
//      frame's layout is fixed when it is created.
//   2. acquire() takes a free buffer of that layout if there is one, marks it
//      live and hands it out. That is a reuse, and reuses() counts it. It is
//      handed out uninitialised: a decoder writes every byte before anybody
//      sees the frame, which is the same reason create_uninitialised exists.
//   3. acquire() with no free buffer of that layout creates one, unless the
//      pool's byte budget or buffer count would be exceeded. When the byte
//      budget is the obstacle, free buffers are dropped oldest first until the
//      new one fits; if it still does not fit, acquire() refuses with
//      kVideoPoolBudgetExhausted and the pool is unchanged.
//   4. A buffer returns to the pool when its last holder releases it, and not
//      before: the pool hands out a std::shared_ptr<frame> whose deleter is the
//      pool's, so "released" means "no holder left", which is the only
//      definition that keeps two holders off one buffer.
//   5. A returning buffer that no longer fits the budget, or that would exceed
//      the buffer count, is dropped instead of kept: the pool never holds more
//      than its budget, and a shrink of the budget takes effect as buffers come
//      back rather than as a copy.
//
// The pool holds no lock and has no thread of its own: a caller that acquires
// from two threads owns the synchronisation, as it does for the scheduler.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "qcore/result.hpp"
#include "qcore/video/frame.hpp"

namespace qcore::video {

// The layout a buffer is reused for. Zero stride means packed, the same
// convention frame::create uses.
struct buffer_layout {
  media::pixel_format format = media::pixel_format::rgba8;
  frame_shape shape{};
  std::uint32_t stride = 0;

  bool operator==(const buffer_layout& other) const = default;
};

struct pool_options {
  // The whole budget for buffers the pool holds, live and free together.
  std::size_t max_bytes = kMaxFrameBytes;
  // How many buffers the pool may hold at once, live and free together.
  std::size_t max_buffers = 8;
};

class frame_pool {
 public:
  // Refuses a pool that can hold nothing: a max_bytes or max_buffers of zero
  // would refuse every acquire, which is a misconfiguration rather than a mode.
  [[nodiscard]] static result<frame_pool> create(pool_options options);

  frame_pool(const frame_pool&) = delete;
  frame_pool& operator=(const frame_pool&) = delete;
  frame_pool(frame_pool&&) noexcept = default;
  frame_pool& operator=(frame_pool&&) noexcept = default;
  ~frame_pool() = default;

  // A frame of the given layout, uninitialised, whose buffer returns to the
  // pool when the last holder releases it. Refuses a layout the frame's own
  // checks refuse (14003, 14004) and a buffer that does not fit the budget
  // (14017).
  [[nodiscard]] result<std::shared_ptr<frame>> acquire(media::pixel_format format,
                                                       frame_shape shape,
                                                       std::uint32_t stride = 0);

  // Buffers the pool is holding for reuse, and their bytes.
  [[nodiscard]] std::size_t free_count() const noexcept;
  [[nodiscard]] std::size_t free_bytes() const noexcept;
  // Buffers currently held by a caller.
  [[nodiscard]] std::size_t live_count() const noexcept;
  // Buffers created because no free one matched, and buffers handed out from
  // the free list. The ratio is what the pool is for.
  [[nodiscard]] std::size_t created() const noexcept;
  [[nodiscard]] std::size_t reuses() const noexcept;
  [[nodiscard]] std::size_t max_bytes() const noexcept;
  [[nodiscard]] std::size_t max_buffers() const noexcept;

  // Drops every free buffer. Live buffers are unaffected and still return to
  // the pool when released, which then keeps them if they fit.
  void clear() noexcept;

 private:
  struct state;

  explicit frame_pool(std::shared_ptr<state> shared);

  // Wraps a buffer the pool owns in the shared_ptr whose deleter returns it.
  [[nodiscard]] std::shared_ptr<frame> hand_out(std::unique_ptr<frame> owned);

  std::shared_ptr<state> state_;
};

}  // namespace qcore::video
