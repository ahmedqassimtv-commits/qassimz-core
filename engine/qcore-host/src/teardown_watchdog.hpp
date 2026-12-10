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
#include <cstdio>
#include <exception>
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

  // Arms the watchdog. Returns true when the thread is running.
  // A zero deadline is a deliberate disable (returns false,
  // arm_failed() stays false). If thread creation itself fails
  // (resource exhaustion), the exception is contained here:
  // start() returns false and arm_failed() is true, so the owner
  // can log the degradation and continue teardown unbounded
  // instead of dying by abort inside the teardown path.
  bool start() {
    if (deadline_.count() <= 0) {
      return false;
    }
    if (thread_.joinable()) {
      return true;
    }
    try {
      // The thread owns a shared_ptr copy of the state plus value copies
      // of the deadline and the action — nothing it touches can be
      // destroyed by the teardown it watches.
      thread_ = std::thread([state = state_, deadline = deadline_,
                             on_timeout = on_timeout_] {
        {
          std::unique_lock lock(state->mutex);
          const bool finished = state->cv.wait_for(lock, deadline, [&state] {
            return state->done.load(std::memory_order_acquire);
          });
          if (finished) {
            return;
          }
          // Re-check under the mutex before firing: finish() may have
          // completed the teardown in the same instant the deadline
          // expired. Firing then would kill a process whose teardown
          // already finished cleanly.
          if (state->done.load(std::memory_order_acquire)) {
            return;
          }
          state->fired.store(true, std::memory_order_release);
        }
        if (on_timeout) {
          on_timeout(state->step.load(std::memory_order_acquire));
        }
      });
    } catch (...) {
      state_->arm_failed.store(true, std::memory_order_release);
      return false;
    }
    return true;
  }

  // True only when start() tried to arm and thread creation failed.
  [[nodiscard]] bool arm_failed() const {
    return state_->arm_failed.load(std::memory_order_acquire);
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
      // Also synchronize under the mutex so the watchdog thread's
      // re-check (under the mutex) observes a consistent done value:
      // either finish() wins and the thread never fires, or the
      // thread already committed to firing and join() below waits
      // for it.
      std::lock_guard lock(state_->mutex);
      state_->done.store(true, std::memory_order_release);
    }
    state_->cv.notify_all();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  [[nodiscard]] bool fired() const {
    return state_->fired.load(std::memory_order_acquire);
  }

  // Returns a thread-safe cancellation token that becomes true as soon as
  // finish() is called, allowing timeout actions to abort before hard
  // termination if clean shutdown completed in the meantime.
  [[nodiscard]] std::shared_ptr<const std::atomic<bool>> done_token()
      const noexcept {
    return std::shared_ptr<const std::atomic<bool>>(state_, &state_->done);
  }

 private:
  struct state {
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> done{false};
    std::atomic<bool> fired{false};
    std::atomic<bool> arm_failed{false};
    std::atomic<const char*> step{"teardown"};
  };

  std::shared_ptr<state> state_;
  std::chrono::milliseconds deadline_;
  action on_timeout_;
  std::thread thread_;
};

// Runs `fn` on a helper thread and waits at most `deadline` for it.
// Returns true when fn completed in time. On timeout the helper is
// detached and false is returned.
//
// THE CALLER'S CONTRACT, because a detached helper can outlive the call:
//   - `fn` must capture only values (or objects it shares by ownership,
//     such as a std::shared_ptr it may still write through), never a
//     reference to a caller local, `this`, or anything the caller frees
//     when the bound expires;
//   - `fn` must not touch state the process tears down after the bound.
//     The logger is the case that matters: the watchdog's own actions
//     run on paths that terminate the process immediately after, so a
//     detached helper there cannot reach a flushed logger, but a caller
//     that carries on running must not let an abandoned helper log.
//     Do the work in the helper, return its outcome by value, and log
//     it in the caller once the bound has returned or expired.
// The watchdog's production action relies on the first rule for its
// captures and satisfies the second by terminating the process.
[[nodiscard]] inline bool run_bounded(std::function<void()> fn,
                                      std::chrono::milliseconds deadline) {
  struct completion {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    bool threw = false;
  };
  auto state = std::make_shared<completion>();
  std::thread helper;
  try {
    helper = std::thread([state, fn = std::move(fn)] {
      bool escaped = false;
      try {
        fn();
      } catch (const std::exception& ex) {
        escaped = true;
        std::fprintf(stderr, "teardown_watchdog: bounded helper threw: %s\n",
                     ex.what());
      } catch (...) {
        escaped = true;
        std::fprintf(
            stderr,
            "teardown_watchdog: bounded helper threw unknown exception\n");
      }
      {
        std::lock_guard lock(state->mutex);
        state->threw = escaped;
        state->done = true;
      }
      state->cv.notify_all();
    });
  } catch (...) {
    // Thread creation failed: report not-completed so the caller
    // proceeds with its unconditional fallback (process
    // termination) instead of dying by exception escape.
    return false;
  }
  bool completed = false;
  bool threw = false;
  {
    std::unique_lock lock(state->mutex);
    completed = state->cv.wait_for(lock, deadline,
                                   [&state] { return state->done; });
    threw = state->threw;
  }
  if (completed) {
    helper.join();
  } else {
    helper.detach();
  }
  return completed && !threw;
}

}  // namespace qcore::host::detail
