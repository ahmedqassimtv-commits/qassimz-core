// The pool: the five rules in pool.hpp, applied (video Stage C).
#include "qcore/video/pool.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "detail/error_util.hpp"

namespace qcore::video {

struct frame_pool::state {
  // One lock owns every mutation of the state below. It is not held across
  // creating a buffer, because that is the mapping the pool exists to avoid
  // repeating (0.6 ms to 6.8 ms per frame in pool.hpp's measurement); it is
  // held across every read and write of the free list and the counters.
  mutable std::mutex mutex;
  pool_options options{};
  std::vector<std::unique_ptr<frame>> free_frames;
  std::size_t free_bytes = 0;
  std::size_t live = 0;
  std::size_t live_bytes = 0;
  std::size_t created = 0;
  std::size_t reuses = 0;
};

namespace {

[[nodiscard]] result<std::shared_ptr<frame>> pool_refused(int code, std::string message) {
  return result<std::shared_ptr<frame>>::err(detail::video_error(code, std::move(message)));
}

// The layout a frame actually has, which is the key rule 1 uses.
[[nodiscard]] buffer_layout layout_of(const frame& image) {
  return buffer_layout{.format = image.format(),
                       .shape = image.shape(),
                       .stride = image.stride()};
}

}  // namespace

result<frame_pool> frame_pool::create(pool_options options) {
  if (options.max_bytes == 0U) {
    return result<frame_pool>::err(detail::video_error(
        errors::kVideoInvalidSchedulerOptions,
        "a pool with no bytes would refuse every acquire"));
  }
  if (options.max_buffers == 0U) {
    return result<frame_pool>::err(detail::video_error(
        errors::kVideoInvalidSchedulerOptions,
        "a pool that may hold no buffers would refuse every acquire"));
  }
  auto shared = std::make_shared<state>();
  shared->options = options;
  return result<frame_pool>::ok(frame_pool{std::move(shared)});
}

frame_pool::frame_pool(std::shared_ptr<state> shared) : state_(std::move(shared)) {}

result<std::shared_ptr<frame>> frame_pool::acquire(media::pixel_format format,
                                                   frame_shape shape,
                                                   std::uint32_t stride) {
  // The layout arithmetic only, with no allocation: a probe frame here would
  // cost exactly what the pool exists to save. Whether the layout is one the
  // frame accepts stays the frame's own answer, asked on the path below that
  // creates a buffer, so there is still one shape authority in the module.
  const auto pixel_bytes = static_cast<std::uint64_t>(media::bytes_per_pixel(format));
  const std::uint64_t row_bytes =
      static_cast<std::uint64_t>(shape.width) * pixel_bytes;
  const std::uint64_t row_stride =
      stride == 0U ? row_bytes : static_cast<std::uint64_t>(stride);
  const auto cap = static_cast<std::uint64_t>(kMaxFrameBytes);
  if (row_stride != 0U && static_cast<std::uint64_t>(shape.height) > cap / row_stride) {
    return pool_refused(errors::kVideoFrameTooLarge,
                        "a buffer of " + std::to_string(shape.width) + "x" +
                            std::to_string(shape.height) + " at stride " +
                            std::to_string(row_stride) + " is over the byte cap");
  }
  const std::size_t needed =
      static_cast<std::size_t>(row_stride * static_cast<std::uint64_t>(shape.height));
  const buffer_layout wanted{.format = format,
                             .shape = shape,
                             .stride = static_cast<std::uint32_t>(row_stride)};

  {
    const std::lock_guard<std::mutex> guard(state_->mutex);

    // Rule 2: a free buffer of exactly this layout is the whole point.
    const auto match = std::find_if(
        state_->free_frames.begin(), state_->free_frames.end(),
        [&wanted](const std::unique_ptr<frame>& held) {
          return layout_of(*held) == wanted;
        });
    if (match != state_->free_frames.end()) {
      std::unique_ptr<frame> taken = std::move(*match);
      state_->free_frames.erase(match);
      const std::size_t bytes = taken->size_bytes();
      state_->free_bytes -= bytes;
      state_->live_bytes += bytes;
      ++state_->live;
      ++state_->reuses;
      return result<std::shared_ptr<frame>>::ok(hand_out(std::move(taken)));
    }

    // Rule 3, in two steps, and the order matters: a buffer that cannot fit
    // even with every free one dropped is refused before anything is dropped,
    // so a refusal is always a no-op on the pool. Only a buffer that could fit
    // is worth emptying the free list for.
    if (state_->live_bytes + needed > state_->options.max_bytes) {
      return pool_refused(errors::kVideoPoolBudgetExhausted,
                          "a buffer of " + std::to_string(needed) +
                              " bytes does not fit a pool of " +
                              std::to_string(state_->options.max_bytes) +
                              " bytes with " + std::to_string(state_->live_bytes) +
                              " bytes live");
    }
    while (state_->live_bytes + state_->free_bytes + needed >
               state_->options.max_bytes &&
           !state_->free_frames.empty()) {
      state_->free_bytes -= state_->free_frames.front()->size_bytes();
      state_->free_frames.erase(state_->free_frames.begin());
    }
    if (state_->live + state_->free_frames.size() >= state_->options.max_buffers) {
      return pool_refused(errors::kVideoPoolBudgetExhausted,
                          "the pool already holds " +
                              std::to_string(state_->live + state_->free_frames.size()) +
                              " buffers, which is its limit");
    }
  }

  // The mapping happens with no lock held. It is the expensive half of an
  // acquire, and holding the lock across it would put every other thread,
  // including one releasing a frame, behind a 0.6 ms to 6.8 ms operation.
  auto made = frame::create_uninitialised(format, shape, stride);
  if (!made.has_value()) {
    return pool_refused(made.error().code, made.error().message);
  }
  auto owned = std::make_unique<frame>(std::move(made).take_value());
  const std::size_t bytes = owned->size_bytes();
  {
    const std::lock_guard<std::mutex> guard(state_->mutex);
    // Rule 3, second half: the pool may have filled while this buffer was
    // being created, and the budget is a promise rather than a target, so the
    // commit re-checks it and drops the new buffer rather than exceed it.
    if (state_->live_bytes + state_->free_bytes + bytes >
            state_->options.max_bytes ||
        state_->live + state_->free_frames.size() >= state_->options.max_buffers) {
      return pool_refused(errors::kVideoPoolBudgetExhausted,
                          "the pool filled while a buffer of " +
                              std::to_string(bytes) + " bytes was being created");
    }
    state_->live_bytes += bytes;
    ++state_->live;
    ++state_->created;
  }
  return result<std::shared_ptr<frame>>::ok(hand_out(std::move(owned)));
}

std::shared_ptr<frame> frame_pool::hand_out(std::unique_ptr<frame> owned) {
  frame* raw = owned.release();
  const std::size_t bytes = raw->size_bytes();
  const std::weak_ptr<state> back = state_;
  // Rules 4 and 5: the buffer comes back when its last holder is gone, and is
  // kept only if the pool still has room for it.
  return std::shared_ptr<frame>(raw, [back, bytes](frame* released) {
    if (const auto home = back.lock()) {
      bool kept = false;
      {
        // This is the path the old contract could not cover: the last holder
        // decides which thread runs this, not the caller of acquire().
        const std::lock_guard<std::mutex> guard(home->mutex);
        home->live_bytes -= bytes;
        --home->live;
        if (home->free_bytes + bytes <= home->options.max_bytes &&
            home->free_frames.size() < home->options.max_buffers) {
          home->free_bytes += bytes;
          home->free_frames.emplace_back(released);
          kept = true;
        }
      }
      if (kept) {
        return;
      }
    }
    // Released with no lock held: freeing a frame's bytes is the same size of
    // operation as creating it.
    delete released;
  });
}

// Inspection reads take the same lock as the writers. They are exact rather
// than approximate, and they can wait for the length of one acquire's
// bookkeeping, which is a find over at most max_buffers entries plus a vector
// erase. They are not noexcept: std::mutex::lock can throw system_error, and a
// noexcept declaration that can terminate is a promise the code cannot keep.
std::size_t frame_pool::free_count() const {
  const std::lock_guard<std::mutex> guard(state_->mutex);
  return state_->free_frames.size();
}
std::size_t frame_pool::free_bytes() const {
  const std::lock_guard<std::mutex> guard(state_->mutex);
  return state_->free_bytes;
}
std::size_t frame_pool::live_count() const {
  const std::lock_guard<std::mutex> guard(state_->mutex);
  return state_->live;
}
std::size_t frame_pool::created() const {
  const std::lock_guard<std::mutex> guard(state_->mutex);
  return state_->created;
}
std::size_t frame_pool::reuses() const {
  const std::lock_guard<std::mutex> guard(state_->mutex);
  return state_->reuses;
}
std::size_t frame_pool::max_bytes() const noexcept { return state_->options.max_bytes; }
std::size_t frame_pool::max_buffers() const noexcept { return state_->options.max_buffers; }

void frame_pool::clear() {
  const std::lock_guard<std::mutex> guard(state_->mutex);
  state_->free_frames.clear();
  state_->free_bytes = 0;
}

}  // namespace qcore::video
