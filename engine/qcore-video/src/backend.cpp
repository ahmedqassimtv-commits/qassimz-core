// The reference backend: the seam in backend.hpp with nothing behind it
// (video Stage B).
//
// It decodes nothing. For each request it produces a frame of the asked-for
// shape whose bytes are a pattern derived from the frame number, so a test can
// prove that the frame it took out of the pipeline is the frame this backend
// produced rather than one that happened to have the right size. That is the
// whole point of it: the driver's contract checks and the scheduler's ordering
// are exercised through a real object on the far side of the seam, without
// binding a decoder, and without a mock of the scheduler in between.
//
// Its faults are deliberate and named: they are how the three cases the driver
// must catch are produced through the real pipeline instead of by hand.
#include "qcore/video/backend.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "detail/error_util.hpp"

namespace qcore::video {
namespace {

[[nodiscard]] result<void> backend_refused(int code, std::string message) {
  return result<void>::err(detail::video_error(code, std::move(message)));
}

// The byte a frame's pattern puts at `offset`. The frame number is in it, so
// two frames of one sequence never look alike.
[[nodiscard]] std::byte pattern_byte(std::int64_t frame_number, std::size_t offset) {
  return static_cast<std::byte>((static_cast<std::uint64_t>(frame_number) * 31U + offset) & 0xFFU);
}

class reference_backend final : public decode_backend {
 public:
  explicit reference_backend(reference_options options) : options_(options) {}

  [[nodiscard]] result<void> submit(const frame_request& request) override {
    if (status_.state != backend_state::running) {
      return backend_refused(errors::kVideoBackendRefused,
                             "this backend has already reported " +
                                 std::string(status_.state == backend_state::ended ? "ended"
                                                                                  : "failed"));
    }
    if (!status_.accepting) {
      return backend_refused(errors::kVideoBackendRefused,
                             "this backend is not accepting work");
    }
    queued_.push_back(request);
    return result<void>::ok();
  }

  [[nodiscard]] result<backend_event> poll() override {
    if (status_.state != backend_state::running) {
      return result<backend_event>::ok(backend_event{status_.state, std::nullopt});
    }
    if (options_.fault == reference_fault::stop_silently_after_two && delivered_ >= 2U) {
      // The work it was given and will never answer: the frame it stopped
      // before producing is the caller's loss, and the driver has to see it.
      queued_.clear();
      return result<backend_event>::ok(backend_event{backend_state::running, std::nullopt});
    }
    if (queued_.empty()) {
      return result<backend_event>::ok(backend_event{backend_state::running, std::nullopt});
    }
    // Reverse order takes the newest request first, which is the shape a
    // backend that finishes frames out of order has.
    const std::size_t index =
        options_.fault == reference_fault::reverse_order ? queued_.size() - 1 : 0;
    const frame_request request = queued_[index];
    queued_.erase(queued_.begin() + static_cast<std::ptrdiff_t>(index));
    ++delivered_;

    auto produced = produce(request);
    if (!produced.has_value()) {
      return result<backend_event>::err(produced.error());
    }
    // A terminal state that follows a frame is reported on the next poll, so
    // the frame is never lost to the state that ends the sequence.
    apply_fault_after_delivery();
    return result<backend_event>::ok(
        backend_event{status_.state, std::move(produced).take_value()});
  }

  [[nodiscard]] backend_status status() const override { return status_; }

 private:
  void apply_fault_after_delivery() {
    switch (options_.fault) {
      case reference_fault::stop_silently_after_two:
        // Stops taking work and never says why: the contract violation the
        // driver has to catch.
        if (delivered_ >= 2U) {
          status_.accepting = false;
        }
        return;
      case reference_fault::end_early:
        status_.state = backend_state::ended;
        status_.accepting = false;
        return;
      case reference_fault::fail_after_one:
        status_.state = backend_state::failed;
        status_.accepting = false;
        status_.error_code = options_.fault_code;
        status_.message = "the reference backend was told to fail";
        return;
      case reference_fault::none:
      case reference_fault::reverse_order:
      case reference_fault::wrong_timestamp:
        return;
    }
  }

  [[nodiscard]] result<frame_response> produce(const frame_request& request) {
    // A decoder path: every byte of the frame is written below, so the
    // buffer is not zero-filled first.
    auto created = frame::create_uninitialised(request.format, request.shape);
    if (!created.has_value()) {
      return result<frame_response>::err(created.error());
    }
    frame image = std::move(created).take_value();
    auto pixels = image.mutable_bytes();
    for (std::size_t i = 0; i < pixels.size(); ++i) {
      pixels[i] = pattern_byte(request.frame_number, i);
    }
    std::shared_ptr<const frame> shared =
        std::make_shared<frame>(std::move(image));
    if (options_.fault != reference_fault::wrong_timestamp) {
      return make_response(request, std::move(shared));
    }
    // One tick late: the scheduler computes the timestamp itself, so this is
    // the response a worker with a broken clock would send.
    const auto expected = ticks_for_frame(request.frame_number, request.rate);
    if (!expected.has_value()) {
      return result<frame_response>::err(expected.error());
    }
    frame_response response{};
    response.request_id = request.request_id;
    response.sequence_id = request.sequence_id;
    response.frame_number = request.frame_number;
    response.presentation_ticks = expected.value() + 1;
    response.image = std::move(shared);
    return result<frame_response>::ok(std::move(response));
  }

  reference_options options_;
  backend_status status_{};
  std::deque<frame_request> queued_;
  std::size_t delivered_ = 0;
};

}  // namespace

std::unique_ptr<decode_backend> make_reference_backend(reference_options options) {
  return std::make_unique<reference_backend>(options);
}

}  // namespace qcore::video
