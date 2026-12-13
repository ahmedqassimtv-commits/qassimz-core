// engine/qcore-host/tests/hop_probe_main.cpp — the startup chain's numbers,
// from a binary whose output ctest captures as its own.
//
// Why a separate binary rather than a gtest case: the host's hop lines reach
// the JUnit report through the shared test binary's captured stdout, and there
// they arrive truncated around a hundred characters, which cuts off
// `elapsed_ms` and `step_ms` - the two numbers the lines exist to carry
// (measured on run 49039843047). A standalone test binary's stdout survives
// intact in the same report (apps/spike-dcomp-webview prints a 212-character
// SPIKE-RESULT line on every run), so the probe takes the same shape.
//
// What it prints, all on stdout, all prefixed `MEASURE ` so the gate echoes
// them into the job log, in this order and for this reason:
//   - one line per hop the chain reached, with both of its numbers;
//   - a summary naming the last hop, the total, and the state startup settled
//     in;
//   - one deliberately long line, printed last.
// The long line is last because the JUnit capture holds one budget of
// characters per testcase rather than one line: on run 49080062962 the
// 300-character line came through whole when it was printed first, and every
// hop line printed after it was gone. The hop numbers come first so they cannot
// be what gets cut.
//
// It starts one real host with the same options shape the host tests use, waits
// for startup to settle, prints, and shuts down. A slow machine is not a
// failure: reaching `running` or `degraded` is success, and a start that never
// settles is the only failure - with the hop lines already printed above it, so
// the log says where it stopped.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifndef QCORE_HOP_PROBE_OUTPUT
#define QCORE_HOP_PROBE_OUTPUT "hop-probe.txt"
#endif

#include "qcore/host/host.hpp"
#include "qcore/host/webview.hpp"

namespace {

using qcore::host::lifecycle_state;
using qcore::host::startup_hop;
using qcore::host::startup_hop_name;
using qcore::host::startup_progress;

// The same numbers the host tests carry, for the same reason: the publish wait
// is derived from measurement (environment hops of 10,449 and 10,620 ms on slow
// asan runs, a cold controller of 26,448 ms cumulative), and the outcome
// ceiling exists only so a stuck host ends the run instead of the job.
constexpr int kPublishSeconds = 60;
constexpr int kOutcomeCeilingSeconds = 180;

// Longer than any per-testcase capture limit observed so far, so the answer is
// visible in the log rather than inferred.
constexpr std::size_t kProbeLineChars = 300;

// Every line goes to stdout and into a report the probe writes to a file at the
// end. The file is not belt-and-braces: ctest's JUnit capture of this binary's
// stdout is not reliable across runs - the same probe carried one line on run
// 49080062962 and none at all on run 49092737208, with the test passing both
// times - and a hop number that arrives sometimes is not an instrument.
std::vector<std::string>& report() {
  static std::vector<std::string> lines;
  return lines;
}

void print_line(const std::string& line) {
  report().push_back(line);
  std::fputs(line.c_str(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

// The report file: QCORE_HOP_PROBE_OUTPUT, set from CMake to the build root so
// the gate finds it beside the JUnit report. A failure to write is printed
// rather than swallowed, because a missing file must not look like a probe that
// had nothing to say.
void write_report() {
  // The path is a compile definition set from CMake, not an environment
  // variable: `std::getenv` is flagged C4996 by MSVC and this tree builds with
  // warnings as errors, and the build root is the one location the gate can find
  // without the workflow passing anything through.
  const std::filesystem::path target = QCORE_HOP_PROBE_OUTPUT;
  std::ofstream out(target, std::ios::trunc);
  if (!out) {
    std::fputs("MEASURE hop-probe failure could not open the report file\n", stdout);
    std::fflush(stdout);
    return;
  }
  for (const std::string& line : report()) {
    out << line << '\n';
  }
  out.flush();
  std::fputs(("MEASURE hop-probe report written to " + target.string() + "\n").c_str(), stdout);
  std::fflush(stdout);
}

std::string hop_line(const qcore::host::startup_hop_timing& timing) {
  return std::string("MEASURE hop ") + startup_hop_name(timing.hop) +
         " elapsed_ms=" + std::to_string(timing.reached_after_ms) +
         " step_ms=" + std::to_string(timing.step_ms);
}

// What the probe thread publishes for the main thread to read.
struct probe_state {
  std::atomic<qcore::host::host*> published{nullptr};
  std::atomic<bool> create_failed{false};
  std::atomic<int> exit_code{-1};
  std::atomic<bool> finished{false};
  std::unique_ptr<qcore::host::host> retired;
};

// The thread entry. A function-try-block, because this callable runs where an
// escaping exception would terminate the process before it printed where
// startup got to - and because clang-tidy's bugprone-exception-escape wants the
// whole body covered. It takes the shared state by value so the pointer cannot
// outlive the state if the thread has to be detached. The lambda form of the
// same thing does not build on MSVC: it parses `[captures]() try` as an
// attribute list and reports C2337 on every capture.
// Both parameters are const references because std::thread decay-copies its
// arguments into the thread's own storage and passes them as lvalues, so the
// copies live as long as the thread does - and clang-tidy's
// performance-unnecessary-value-param is right that the by-value form copies
// them twice.
void run_host_on_thread(const std::shared_ptr<probe_state>& shared,
                        const std::filesystem::path& root) try {
  qcore::host::host_options options;
  options.app_id = "QASSIMZ.HopProbe";
  options.webview.user_data_folder = root / "webview";
  options.activation_root = root / "activation";
  auto created = qcore::host::host::create(options);
  if (!created.has_value()) {
    shared->create_failed.store(true, std::memory_order_release);
    shared->finished.store(true, std::memory_order_release);
    return;
  }
  auto host_instance = std::move(created).take_value();
  shared->published.store(host_instance.get(), std::memory_order_release);
  shared->exit_code.store(host_instance->run(), std::memory_order_release);
  shared->retired = std::move(host_instance);
  shared->finished.store(true, std::memory_order_release);
} catch (...) {
  shared->create_failed.store(true, std::memory_order_release);
  shared->finished.store(true, std::memory_order_release);
}

}  // namespace

int run_probe() {
  const auto started_at = std::chrono::steady_clock::now();
  const auto root =
      std::filesystem::temp_directory_path() /
      ("qcore-hop-probe-" +
       std::to_string(static_cast<long long>(
           std::chrono::duration_cast<std::chrono::microseconds>(
               started_at.time_since_epoch())
               .count())));
  std::error_code ec;
  std::filesystem::create_directories(root, ec);

  auto shared = std::make_shared<probe_state>();
  std::thread runner(run_host_on_thread, shared, root);

  qcore::host::host* host_instance = nullptr;
  const auto publish_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(kPublishSeconds);
  while (std::chrono::steady_clock::now() < publish_deadline) {
    host_instance = shared->published.load(std::memory_order_acquire);
    if (host_instance != nullptr ||
        shared->create_failed.load(std::memory_order_acquire)) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  int exit_status = 0;
  if (host_instance == nullptr) {
    print_line(
        "MEASURE hop-probe failure host::create did not publish within the "
        "wait");
    exit_status = 1;
  } else {
    lifecycle_state state = host_instance->current_state();
    const auto ceiling = std::chrono::steady_clock::now() +
                         std::chrono::seconds(kOutcomeCeilingSeconds);
    while (std::chrono::steady_clock::now() < ceiling) {
      state = host_instance->current_state();
      if (state == lifecycle_state::running ||
          state == lifecycle_state::degraded ||
          shared->exit_code.load(std::memory_order_acquire) != -1) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    const qcore::host::host::startup_status status =
        host_instance->startup_status_snapshot();
    const startup_progress progress = status.progress;
    for (const qcore::host::startup_hop_timing& timing : progress.hops) {
      if (timing.hop == startup_hop::none) {
        continue;
      }
      print_line(hop_line(timing));
    }
    print_line(std::string("MEASURE hop-summary last=") +
               startup_hop_name(progress.last_hop) +
               " elapsed_ms=" + std::to_string(progress.elapsed_ms) +
               " state=" + std::to_string(static_cast<int>(state)) +
               " hops=" + std::to_string(progress.hops.size()));

    if (state != lifecycle_state::running &&
        state != lifecycle_state::degraded) {
      print_line(
          "MEASURE hop-probe failure startup did not settle in running or "
          "degraded");
      if (!status.failure_message.empty()) {
        print_line("MEASURE hop-probe recorded: " + status.failure_message);
      }
      exit_status = 1;
    }

    static_cast<void>(host_instance->request_shutdown());
    const auto shutdown_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (std::chrono::steady_clock::now() < shutdown_deadline &&
           shared->exit_code.load(std::memory_order_acquire) == -1) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (shared->exit_code.load(std::memory_order_acquire) == -1) {
      print_line("MEASURE hop-probe failure run() did not return after shutdown");
      exit_status = 1;
    }
  }

  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    runner.detach();
  }
  std::filesystem::remove_all(root, ec);
  // Last, and deliberately: the JUnit capture holds one budget of characters
  // per testcase, not one line, so a long line printed first consumes the space
  // the hop numbers need (run 49080062962: the 300-character line arrived whole
  // and every hop line after it was gone). The hop lines come first for that
  // reason; this one is the experiment, and it may be the line that gets cut.
  print_line("MEASURE probe-line chars=" + std::to_string(kProbeLineChars) +
             " " + std::string(kProbeLineChars, 'x'));
  write_report();
  return exit_status;
}

// clang-tidy's bugprone-exception-escape is right about this file: path
// construction, thread creation and the host's own calls can throw, and a
// process that dies on an exception prints none of the hop lines it exists to
// print. The catch is here rather than spread through the body so the failure
// still reaches the log as a MEASURE line.
int main() {
  // The handlers use the C stdio path directly: a handler that allocates could
  // throw on its own, which is the same escape the check is about.
  try {
    return run_probe();
  } catch (const std::exception&) {
    std::fputs("MEASURE hop-probe failure exception: std::exception\n", stdout);
    std::fflush(stdout);
    return 1;
  } catch (...) {
    std::fputs("MEASURE hop-probe failure exception: unknown\n", stdout);
    std::fflush(stdout);
    return 1;
  }
}
