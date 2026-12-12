// qcore::video::frame_pool — decoder buffers that are reused instead of
// remapped (video Stage C).
//
// Why this exists, and the measurement that qualifies it (REG-193):
//
// A frame the allocator hands back to the kernel is paid for on every frame: the
// mapping, and the first write's page faults. Measured on one core of an EPYC
// 9655, a 33.8 MiB frame (4096x2160 rgba8) costs 6.8 ms that way and 0.60 ms
// from a pooled buffer; a 63.3 MiB frame (4K rgba16) costs 12.8 ms and 1.32 ms.
// The pooled figures are the decoder write alone; finding the buffer is 0.04
// microseconds.
//
// The saving is conditional, and the condition belongs to the allocator, not to
// us. glibc raises its dynamic mmap threshold to the size of a freed mapping,
// capped at 32 MiB, so below that cap a repeated same-size allocation stops
// being a mapping after the first two frames: at 4K rgba8 (31.6 MiB, just under
// the cap) a fresh frame costs 0.24 ms in steady state, the same as a pooled
// one, and the pool saves nothing at all. Above the cap it never stops paying:
// 33.8 MiB and 63.3 MiB pay the mapping on every frame. The same 33.8 MiB frame
// also measured 0.6 ms when the kernel served the mapping with huge pages and
// 6.8 ms when it did not, so the per-frame cost of a fresh mapping is not
// something a caller can predict.
//
// What the pool buys is the predictable number rather than the fast one: a
// reused buffer costs the decoder write and nothing else, at every size,
// whatever the allocator and the kernel are doing, and the budget bounds the
// working set instead of leaving it to what the decoder happens to leave behind.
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
//      kVideoPoolBudgetExhausted and the pool is unchanged. Creating the
//      buffer happens with no lock held, so the commit re-checks the budget
//      afterwards: if another thread filled the pool in the meantime, the new
//      buffer is dropped and the call refuses with the same code. The budget
//      is a promise, so it is never exceeded to make one acquire succeed.
//   4. A buffer returns to the pool when its last holder releases it, and not
//      before: the pool hands out a std::shared_ptr<frame> whose deleter is the
//      pool's, so "released" means "no holder left", which is the only
//      definition that keeps two holders off one buffer.
//   5. A returning buffer that no longer fits the budget, or that would exceed
//      the buffer count, is dropped instead of kept: the pool never holds more
//      than its budget, and a shrink of the budget takes effect as buffers come
//      back rather than as a copy.
//
// The pool is safe to use from any thread, and it has to be. Its state is
// guarded by one internal lock, and the reason it is the pool's lock rather
// than the caller's is rule 4: the last holder of a frame decides which thread
// releases it, and the caller of acquire() does not choose that thread. A
// contract that asked the caller to synchronise could not cover the release
// path at all.
//
// The lock is not held across creating or destroying a buffer, which are the
// same order of operation as a mapping. Everything else, the free-list search,
// the budget arithmetic and the counters, happens under it, so the pool's
// guarantees hold under any interleaving rather than under the one a test
// happened to produce.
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

  // Buffers the pool is holding for reuse, and their bytes. These reads take
  // the pool's lock: they are exact rather than approximate, and they can wait
  // for the length of one acquire's bookkeeping. They are not noexcept because
  // locking is not, and a noexcept declaration that can terminate is worse
  // than a signature that admits what it does.
  [[nodiscard]] std::size_t free_count() const;
  [[nodiscard]] std::size_t free_bytes() const;
  // Buffers currently held by a caller.
  [[nodiscard]] std::size_t live_count() const;
  // Buffers created because no free one matched, and buffers handed out from
  // the free list. The ratio is what the pool is for.
  [[nodiscard]] std::size_t created() const;
  [[nodiscard]] std::size_t reuses() const;
  [[nodiscard]] std::size_t max_bytes() const noexcept;
  [[nodiscard]] std::size_t max_buffers() const noexcept;

  // Drops every free buffer. Live buffers are unaffected and still return to
  // the pool when released, which then keeps them if they fit.
  void clear();

 private:
  struct state;

  explicit frame_pool(std::shared_ptr<state> shared);

  // Wraps a buffer the pool owns in the shared_ptr whose deleter returns it.
  [[nodiscard]] std::shared_ptr<frame> hand_out(std::unique_ptr<frame> owned);

  std::shared_ptr<state> state_;
};

}  // namespace qcore::video
