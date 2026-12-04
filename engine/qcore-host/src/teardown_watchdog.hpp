// Bounded-teardown watchdog (Issue #28).
//
// The running-path teardown in host::request_shutdown() is synchronous:
// WebView2 controller Close() and COM releases can block for a long
// time on a loaded machine, and the UI thread stuck inside them cannot
// pump WM_QUIT. This watchdog bounds that: a thread waits one deadline
// while the owner reports teardown steps; if the deadline expires with
// teardown unfinished, the watchdog invokes the owner's action with
// the current step name (production: log fatal, flush, terminate the
// process with the teardown-failure exit code).
//
// Thread-safety contract: the watchdog thread touches ONLY its own
// heap state (shared_ptr copy) and value copies (deadline, action).
// Step names are string literals stored in an atomic pointer — never
// a reference into an object the teardown may destroy. finish() is
// race-free: it stores done, notifies, and joins; the thread exits
// promptly on notification, so the normal path pays no deadline wait.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace qcore::host::detail {

class teardown_watchdog {
 public:
  using action = std::function<void(const char* step)>;

  // A deadline of zero disables the watchdog (start() is a no-op and
  // finish() returns immediately).
  teardown_watchdog(std::chrono::milliseconds deadline, action on_timeout)
      : state_(std::make_shared<state>()),
        deadline_(deadline),
        on_timeout_(std::move(on_timeout)) {}

  teardown_watchdog(const teardown_watchdog&) = delete;
  teardown_watchdog& operator=(const teardown_watchdog&) = delete;
  teardown_watchdog(teardown_watchdog&&) = delete;
  teardown_watchdog& operator=(teardown_watchdog&&) = delete;

  ~teardown_watchdog() { finish(); }

  void start() {
    if (deadline_.count() <= 0 || thread_.joinable()) {
      return;
    }
    // The thread owns a shared_ptr copy of the state plus value copies
    // of the deadline and the action — nothing it touches can be
    // destroyed by the teardown it watches.
    thread_ = std::thread([state = state_, deadline = deadline_,
                           on_timeout = on_timeout_] {
      bool finished = false;
      {
        std::unique_lock lock(state->mutex);
        finished = state->cv.wait_for(lock, deadline, [&state] {
          return state->done.load(std::memory_order_acquire);
        });
      }
      if (!finished) {
        state->fired.store(true, std::memory_order_release);
        if (on_timeout) {
          on_timeout(state->step.load(std::memory_order_acquire));
        }
      }
    });
  }

  // Reports the teardown step about to run. `step` must be a string
  // literal (or otherwise outlive the process): only the pointer is
  // stored, atomically.
  void set_step(const char* step) {
    state_->step.store(step, std::memory_order_release);
  }

  // Marks teardown complete and joins the watchdog thread. Returns
  // promptly: the thread wakes on the notification, never on the
  // deadline. Idempotent.
  void finish() {
    state_->done.store(true, std::memory_order_release);
    {
      std::lock_guard lock(state_->mutex);
    }
    state_->cv.notify_all();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  [[nodiscard]] bool fired() const {
    return state_->fired.load(std::memory_order_acquire);
  }

 private:
  struct state {
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> done{false};
    std::atomic<bool> fired{false};
    std::atomic<const char*> step{"teardown"};
  };

  std::shared_ptr<state> state_;
  std::chrono::milliseconds deadline_;
  action on_timeout_;
  std::thread thread_;
};

}  // namespace qcore::host::detail
