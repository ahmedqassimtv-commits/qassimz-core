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
// It starts forty-eight real hosts in a row, cycling four conditions: serial
// (nothing else running), host_before (a second host's create is already in
// flight when the measured start begins), host_after (the second host starts
// just after the measured one does), and burner (a thread spinning on one core
// instead of a second host). Cycling rather than blocking keeps the position in
// the loop from standing in for the condition, and every condition runs in every
// job. Each start uses the same options shape the host tests use, waits to
// settle, prints, and shuts down between starts.
// One start per CI run gives one number; the question the numbers ask is
// whether a step is ever slow, so the probe runs a loop and prints every value
// rather than an average of them:
//   - one `MEASURE run index=<n>` line per start, with the distance from each
//     request hop to its completion hop (environment, controller, navigation),
//     the total, the state and the hop count;
//   - the six raw hop lines for the first start, in the shape earlier runs were
//     read in;
//   - one `MEASURE hop-distribution` line counting how many values fell in each
//     mode, naming every value that landed between them, and counting the runs
//     where a request hop printed without its completion hop.
// A slow machine is not a failure: reaching `running` or `degraded` is success,
// and the only failure is a start that never publishes or one that publishes
// and never settles - with the hop lines already printed above it, so the log
// says where it stopped. A loop whose budget runs out before the last start is
// not a failure either: the per-start cap is what bounds a hung start, and how
// many starts a runner fits in 150 s is a property of the runner rather than of
// the thing being measured. The partial distributions are printed with planned
// and completed on every arm, so a short sample reads as a short sample instead
// of as a pass.
//
// Each start gets a fresh WebView2 user-data folder, so every run is a first
// start for its folder rather than a warm reuse of the previous one's cache.
// That is the case a user meets when the app opens, and it is why a run's
// position in the loop is printed: if position correlates with a slow run it is
// the process warming up, not the folder.
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <exception>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifndef QCORE_HOP_PROBE_OUTPUT
#define QCORE_HOP_PROBE_OUTPUT "hop-probe.txt"
#endif

#ifdef _WIN32
// NOMINMAX and WIN32_LEAN_AND_MEAN are defined by the build for this target
// (see the compiler line in the job log); defining them here as well is a
// C4005 macro redefinition, which this tree builds as an error.
#include <windows.h>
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

// One start is capped at 60 s so a stuck host ends that run rather than the
// job, and the whole loop is capped at 150 s, which is inside the 180 s ctest
// timeout this test carries (QASSIMZ_TEST_TIMEOUT). Both ceilings sit above the
// worst measured cold path (26,448 ms cumulative on run 48863195940).
constexpr int kOutcomeCeilingSeconds = 60;
constexpr int kTotalBudgetSeconds = 150;

// Four conditions, cycling: serial (nothing else running), host_before (a
// second host's create is already in flight when the measured start begins),
// host_after (the second host starts just after the measured one does), and
// burner (a thread spinning on one core instead of a second host). Cycling
// rather than running one condition and then the next keeps the position in the
// loop from standing in for the condition.
//
// The burner is the control that says what kind of contention matters: if plain
// CPU load slows navigation the same way a second host does, the effect is
// machine scheduling; if only a second host does it, the serialisation is
// inside WebView2 - a shared browser process, a shared user-data lock - which is
// a different fix. host_before against host_after separates "two environments
// starting together" from "a second host existing at all".
enum class arm : std::uint8_t { serial, host_before, host_after, burner };

// How many host starts one run of the probe performs, from the budget rather
// than from a round number, and divided evenly across the four conditions. A
// serial start costs about 1.4 s including shutdown and a loaded one about 2.5 s,
// so forty-eight starts are about 105 s of the 150 s loop budget and leave room
// for a slow one. Twelve per condition is enough to compare medians between
// conditions, which is the question that survives; it is not enough to
// characterise a once-in-sixty tail, and the line says so with the bound.
constexpr int kRuns = 48;

// The two modes the measurements have shown, and the gap between them: a hop
// step is either single-digit milliseconds or about ten seconds, with nothing
// observed in between. The thresholds are the boundary of "in between" rather
// than a definition of either mode, and every value that lands there is
// printed by name.
constexpr long long kFastMs = 1000;
constexpr long long kSlowMs = 5000;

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

// The wall clock at the moment a start began, to the millisecond, in UTC. A
// slow start that lands at a particular time of day is a different defect from
// one that lands at a particular position in the loop, and the line cannot tell
// them apart without this.
std::string utc_now() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
  const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                          now.time_since_epoch())
                          .count() %
                      1000;
  std::tm utc{};
#ifdef _WIN32
  ::gmtime_s(&utc, &seconds);
#else
  ::gmtime_r(&seconds, &utc);
#endif
  std::ostringstream text;
  text << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.'
       << std::setw(3) << std::setfill('0') << millis << 'Z';
  return text.str();
}

#ifdef _WIN32
// One registry value, read from the key path given. The path is not asserted
// from memory: both the 64-bit and the WOW6432Node view are read and both are
// printed, so a disagreement is visible rather than resolved by a guess.
std::string read_pv_value(const wchar_t* subkey) {
  // One call rather than open-then-query: RegGetValueW takes the value name
  // directly, and its parameters are all pointers or strings, so it does not
  // trip the /analyze annotation check (C6553) that RegOpenKeyExW's reserved
  // DWORD parameter does in this SDK.
  wchar_t buffer[128] = {};
  DWORD bytes = static_cast<DWORD>(sizeof(buffer));
  DWORD type = 0;
  const LONG status = ::RegGetValueW(HKEY_LOCAL_MACHINE, subkey, L"pv",
                                     RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                                     &type, buffer, &bytes);
  std::string value;
  if (status != ERROR_SUCCESS) {
    return value;
  }
  for (const wchar_t* cursor = buffer; *cursor != L'\0'; ++cursor) {
    if (*cursor < 128) {
      value.push_back(static_cast<char>(*cursor));
    }
  }
  return value;
}
#endif

// The Evergreen Runtime's version, from wherever it can actually be read, with
// the source named. A blank field that means "unreadable" and a blank field
// that means "absent" are different facts, so the source is printed beside the
// value.
struct runtime_probe {
  std::string version;
  std::string source;
  std::string detail;
};

bool looks_like_version(const std::string& text) {
  if (text.empty()) {
    return false;
  }
  for (const char character : text) {
    if (character != '.' && (character < '0' || character > '9')) {
      return false;
    }
  }
  return true;
}

// A dotted numeric version as its components. Parsed with strtoll and checked
// rather than atoll, which cannot report a value it could not convert; an
// unparseable piece yields an empty vector, which compares as older than
// anything.
std::vector<long long> version_parts(const std::string& text) {
  std::vector<long long> parts;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t dot = text.find('.', start);
    const std::string piece =
        text.substr(start, dot == std::string::npos ? std::string::npos
                                                    : dot - start);
    char* end = nullptr;
    const long long value = std::strtoll(piece.c_str(), &end, 10);
    if (end == piece.c_str() || *end != '\0') {
      return std::vector<long long>();
    }
    parts.push_back(value);
    if (dot == std::string::npos) {
      break;
    }
    start = dot + 1;
  }
  return parts;
}

// One environment variable, through Win32 rather than std::getenv: getenv is
// C4996 under this tree's warnings-as-errors, the same reason the report path is
// a compile definition rather than an environment read.
std::string environment_variable(const wchar_t* name) {
  wchar_t buffer[MAX_PATH] = {};
  const DWORD written =
      ::GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(MAX_PATH));
  std::string value;
  if (written == 0 || written >= static_cast<DWORD>(MAX_PATH)) {
    return value;
  }
  for (DWORD index = 0; index < written; ++index) {
    if (buffer[index] < 128) {
      value.push_back(static_cast<char>(buffer[index]));
    }
  }
  return value;
}

// The installed runtimes, from the directories the Evergreen installer creates:
// one subdirectory per version under the EdgeWebView Application folder. Both
// the 32-bit and the 64-bit Program Files locations are tried, because which one
// holds the runtime depends on how it was installed.
std::vector<std::string> runtime_directories() {
  std::vector<std::string> found;
  const wchar_t* const bases[] = {L"ProgramFiles(x86)", L"ProgramFiles"};
  for (const wchar_t* const variable : bases) {
    const std::string base = environment_variable(variable);
    if (base.empty()) {
      continue;
    }
    const std::filesystem::path application =
        std::filesystem::path(base) / "Microsoft" / "EdgeWebView" /
        "Application";
    std::error_code ec;
    if (!std::filesystem::is_directory(application, ec)) {
      continue;
    }
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(application, ec)) {
      if (!entry.is_directory(ec)) {
        continue;
      }
      const std::string name = entry.path().filename().string();
      if (looks_like_version(name)) {
        found.push_back(name);
      }
    }
  }
  return found;
}

runtime_probe probe_runtime_version() {
  runtime_probe probe;
  std::string view_64;
  std::string view_32;
#ifdef _WIN32
  view_64 = read_pv_value(
      L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\"
      L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}");
  view_32 = read_pv_value(
      L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\"
      L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}");
#endif
  probe.detail = "hklm64=" + (view_64.empty() ? "none" : view_64) +
                 " hklm32=" + (view_32.empty() ? "none" : view_32);
  if (!view_64.empty() && !view_32.empty() && view_64 != view_32) {
    probe.detail += " views_differ=yes";
  }
  if (!view_64.empty()) {
    probe.version = view_64;
    probe.source = "registry";
  } else if (!view_32.empty()) {
    probe.version = view_32;
    probe.source = "registry";
  }
  const std::vector<std::string> directories = runtime_directories();
  probe.detail += " dirs=" + std::to_string(directories.size());
  std::string highest;
  for (const std::string& candidate : directories) {
    // std::vector's own comparison, so no helper takes two versions side by
    // side where they could be swapped.
    if (highest.empty() || version_parts(candidate) > version_parts(highest)) {
      highest = candidate;
    }
  }
  if (probe.version.empty() && !highest.empty()) {
    probe.version = highest;
    probe.source = "dir";
  }
  if (!highest.empty()) {
    probe.detail += " dir_highest=" + highest;
  }
  if (probe.version.empty()) {
    probe.source = "unknown";
  }
  return probe;
}

// One start's numbers, taken from the hop timings the host recorded.
struct run_result {
  bool published = false;
  bool settled = false;
  bool shutdown = false;
  int state = -1;
  int hops = 0;
  long long environment_ms = -1;
  long long controller_ms = -1;
  long long navigation_ms = -1;
  long long total_ms = 0;
  bool controller_requested_only = false;
  bool navigation_requested_only = false;
};

long long reached(const startup_progress& progress, startup_hop hop) {
  for (const qcore::host::startup_hop_timing& timing : progress.hops) {
    if (timing.hop == hop) {
      return static_cast<long long>(timing.reached_after_ms);
    }
  }
  return -1;
}

// A request hop and the completion hop it belongs to, in one value: two
// startup_hop parameters side by side are the kind of pair that gets swapped by
// accident, and clang-tidy's bugprone-easily-swappable-parameters is right to
// refuse them.
struct hop_pair {
  startup_hop requested;
  startup_hop completed;
};

// The distance from a request hop to its completion hop: the number that says
// how long the call itself took, as opposed to when in the chain it finished.
long long span(const startup_progress& progress, const hop_pair& hops) {
  const long long from = reached(progress, hops.requested);
  const long long to = reached(progress, hops.completed);
  if (from < 0 || to < 0) {
    return -1;
  }
  return to - from;
}

const char* arm_label(arm which) {
  switch (which) {
    case arm::host_before:
      return "host_before";
    case arm::host_after:
      return "host_after";
    case arm::burner:
      return "burner";
    case arm::serial:
    default:
      return "serial";
  }
}

// One core's worth of load, for the burner condition: arithmetic on a value the
// compiler cannot fold away, stopped by the flag. Not a benchmark - it exists to
// put a busy core next to the measured start without a second WebView2 host.
void run_burner(const std::atomic<bool>& stop) {
  double accumulator = 1.0;
  std::uint64_t counter = 1;
  while (!stop.load(std::memory_order_relaxed)) {
    for (int step = 0; step < 20000; ++step) {
      accumulator = accumulator * 1.000001 + 0.000001;
      counter = counter * 6364136223846793005ULL + 1442695040888963407ULL;
    }
    if (accumulator > 1e12 || counter == 0) {
      accumulator = 1.0;
    }
  }
}

run_result run_once(int index, arm which) {
  const auto started_at = std::chrono::steady_clock::now();
  const std::string began_utc = utc_now();
  const auto root =
      std::filesystem::temp_directory_path() /
      ("qcore-hop-probe-" + std::to_string(index) + "-" +
       std::to_string(static_cast<long long>(
           std::chrono::duration_cast<std::chrono::microseconds>(
               started_at.time_since_epoch())
               .count())));
  std::error_code ec;
  std::filesystem::create_directories(root, ec);

  // host_before: a second host starts first and is given a moment to reach its
  // create call, so the measured start lands inside it. host_after: the measured
  // start goes first and the second host joins it a moment later, which
  // separates "two environments starting together" from "a second host existing
  // at all". burner: one thread spinning on a core instead of a second host, so
  // plain CPU load can be compared with WebView2 contention.
  std::shared_ptr<probe_state> load_state;
  std::thread load_runner;
  std::filesystem::path load_root;
  std::atomic<bool> burner_stop{false};
  std::thread burner_runner;
  const auto start_load_host = [&]() {
    load_root = root.parent_path() / (root.filename().string() + "-load");
    std::filesystem::create_directories(load_root, ec);
    load_state = std::make_shared<probe_state>();
    load_runner = std::thread(run_host_on_thread, load_state, load_root);
  };
  if (which == arm::host_before) {
    start_load_host();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  if (which == arm::burner) {
    burner_runner = std::thread(run_burner, std::ref(burner_stop));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }

  run_result result;
  auto shared = std::make_shared<probe_state>();
  std::thread runner(run_host_on_thread, shared, root);
  if (which == arm::host_after) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    start_load_host();
  }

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

  if (host_instance == nullptr) {
    print_line("MEASURE run index=" + std::to_string(index) +
               " failure host::create did not publish within the wait");
    if (shared->finished.load(std::memory_order_acquire)) {
      runner.join();
    } else {
      runner.detach();
    }
    std::filesystem::remove_all(root, ec);
    return result;
  }
  result.published = true;

  lifecycle_state state = host_instance->current_state();
  const auto ceiling =
      std::chrono::steady_clock::now() + std::chrono::seconds(kOutcomeCeilingSeconds);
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
  result.state = static_cast<int>(state);
  result.hops = static_cast<int>(progress.hops.size());
  result.total_ms = static_cast<long long>(progress.elapsed_ms);
  result.environment_ms =
      span(progress, hop_pair{startup_hop::environment_requested,
                              startup_hop::environment_created});
  result.controller_ms =
      span(progress, hop_pair{startup_hop::controller_requested,
                              startup_hop::controller_created});
  result.navigation_ms =
      span(progress, hop_pair{startup_hop::navigation_requested,
                              startup_hop::navigation_completed});
  // A request hop with no completion hop is the only visible difference
  // between "the call is still running" and "the callback never arrived".
  result.controller_requested_only =
      reached(progress, startup_hop::controller_requested) >= 0 &&
      reached(progress, startup_hop::controller_created) < 0;
  result.navigation_requested_only =
      reached(progress, startup_hop::navigation_requested) >= 0 &&
      reached(progress, startup_hop::navigation_completed) < 0;

  // The raw hop lines for the first start only: they carry the same numbers as
  // the compact line below in the shape the earlier runs were read in, and one
  // start's worth of them is enough to read the chain.
  if (index == 1) {
    for (const qcore::host::startup_hop_timing& timing : progress.hops) {
      if (timing.hop == startup_hop::none) {
        continue;
      }
      print_line(hop_line(timing));
    }
  }

  std::string requests = "none";
  if (result.controller_requested_only) {
    requests = "controller requested";
  }
  if (result.navigation_requested_only) {
    requests += (requests == "none" ? "" : ",");
    requests += "navigation requested";
  }
  print_line("MEASURE run index=" + std::to_string(index) +
             " arm=" + arm_label(which) +
             " began_utc=" + began_utc +
             " env_ms=" + std::to_string(result.environment_ms) +
             " ctrl_ms=" + std::to_string(result.controller_ms) +
             " nav_ms=" + std::to_string(result.navigation_ms) +
             " total_ms=" + std::to_string(result.total_ms) +
             " state=" + std::to_string(result.state) +
             " hops=" + std::to_string(result.hops) +
             " request_without_completion=" + requests);

  if (state == lifecycle_state::running ||
      state == lifecycle_state::degraded) {
    result.settled = true;
  } else {
    print_line("MEASURE run index=" + std::to_string(index) +
               " failure startup did not settle in running or degraded");
    if (!status.failure_message.empty()) {
      print_line("MEASURE run index=" + std::to_string(index) +
                 " recorded: " + status.failure_message);
    }
  }

  static_cast<void>(host_instance->request_shutdown());
  const auto shutdown_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (std::chrono::steady_clock::now() < shutdown_deadline &&
         shared->exit_code.load(std::memory_order_acquire) == -1) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (shared->exit_code.load(std::memory_order_acquire) == -1) {
    print_line("MEASURE run index=" + std::to_string(index) +
               " failure run() did not return after shutdown");
  } else {
    result.shutdown = true;
  }

  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    runner.detach();
  }

  if (burner_runner.joinable()) {
    burner_stop.store(true, std::memory_order_relaxed);
    burner_runner.join();
  }

  if (load_state != nullptr) {
    qcore::host::host* const load_host =
        load_state->published.load(std::memory_order_acquire);
    if (load_host != nullptr) {
      static_cast<void>(load_host->request_shutdown());
    }
    const auto load_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (std::chrono::steady_clock::now() < load_deadline &&
           !load_state->finished.load(std::memory_order_acquire)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (load_state->finished.load(std::memory_order_acquire)) {
      load_runner.join();
    } else {
      load_runner.detach();
    }
    std::filesystem::remove_all(load_root, ec);
  }

  std::filesystem::remove_all(root, ec);
  return result;
}

// Where one value sits: fast, slow, or in the gap nobody has observed yet.
enum class mode : std::uint8_t { missing, fast, slow, between };

mode classify(long long value_ms) {
  if (value_ms < 0) {
    return mode::missing;
  }
  if (value_ms < kFastMs) {
    return mode::fast;
  }
  if (value_ms >= kSlowMs) {
    return mode::slow;
  }
  return mode::between;
}

struct tally {
  int fast = 0;
  int slow = 0;
  int between = 0;
  int missing = 0;
  std::vector<long long> between_values;
  // Every value, because a hop whose values form a continuum rather than two
  // modes needs min, median and max to show that - the navigation hop turned
  // out to be one, and a count of "fast" would have hidden it.
  std::vector<long long> values;

  void add(long long value_ms) {
    if (value_ms >= 0) {
      values.push_back(value_ms);
    }
    switch (classify(value_ms)) {
      case mode::fast:
        ++fast;
        break;
      case mode::slow:
        ++slow;
        break;
      case mode::between:
        ++between;
        between_values.push_back(value_ms);
        break;
      case mode::missing:
      default:
        ++missing;
        break;
    }
  }

  std::string render() const {
    std::string out = "fast=" + std::to_string(fast) +
                      " slow=" + std::to_string(slow) +
                      " between=" + std::to_string(between) +
                      " missing=" + std::to_string(missing);
    if (!values.empty()) {
      std::vector<long long> sorted = values;
      std::sort(sorted.begin(), sorted.end());
      out += " min_ms=" + std::to_string(sorted.front()) +
             " med_ms=" + std::to_string(sorted[sorted.size() / 2]) +
             " max_ms=" + std::to_string(sorted.back());
    }
    if (!between_values.empty()) {
      out += " between_ms=";
      for (std::size_t index = 0; index < between_values.size(); ++index) {
        if (index != 0) {
          out += ",";
        }
        out += std::to_string(between_values[index]);
      }
    }
    return out;
  }
};

// One arm's totals: the three hop tallies plus what happened to the starts.
struct arm_totals {
  tally environment;
  tally controller;
  tally navigation;
  int planned = 0;
  int completed = 0;
  int settled = 0;
  int request_only = 0;
  long long min_total = -1;
  long long max_total = -1;
  long long wall_ms = 0;
};

void print_arm_distribution(const arm_totals& totals, const std::string& name) {
  std::string slow_bound = "not_applicable";
  if (totals.completed > 0 &&
      totals.environment.slow + totals.controller.slow +
              totals.navigation.slow ==
          0) {
    // No slow value in N runs is not "the slow mode is gone": it bounds the
    // rate. The 95% upper bound for zero events in N independent trials is
    // 1 - 0.05^(1/N), so the line states what the run can and cannot say.
    const double bound =
        (1.0 - std::pow(0.05, 1.0 / static_cast<double>(totals.completed))) *
        100.0;
    slow_bound = std::to_string(bound);
    slow_bound = slow_bound.substr(0, slow_bound.find('.') + 2);
  }
  print_line("MEASURE hop-distribution arm=" + name +
             " planned=" + std::to_string(totals.planned) +
             " completed=" + std::to_string(totals.completed) +
             " settled=" + std::to_string(totals.settled) +
             " env[" + totals.environment.render() + "]" +
             " ctrl[" + totals.controller.render() + "]" +
             " nav[" + totals.navigation.render() + "]" +
             " total_min_ms=" + std::to_string(totals.min_total) +
             " total_max_ms=" + std::to_string(totals.max_total) +
             " request_without_completion_runs=" +
             std::to_string(totals.request_only) +
             " loop_wall_ms=" + std::to_string(totals.wall_ms) +
             " no_slow_95pct_upper_bound_pct=" + slow_bound +
             " fast_below_ms=" + std::to_string(kFastMs) +
             " slow_from_ms=" + std::to_string(kSlowMs));
}

int run_probe() {
  const runtime_probe runtime = probe_runtime_version();
  print_line("MEASURE probe-environment webview_runtime=" +
             (runtime.version.empty() ? "unknown" : runtime.version) +
             " source=" + runtime.source + " detail=" + runtime.detail +
             " started_utc=" + utc_now());

  constexpr int kArmCount = 4;
  const arm arms[kArmCount] = {arm::serial, arm::host_before, arm::host_after,
                               arm::burner};
  const auto loop_started_at = std::chrono::steady_clock::now();
  arm_totals totals[kArmCount];
  for (int slot = 0; slot < kArmCount; ++slot) {
    totals[slot].planned = kRuns / kArmCount + (slot < kRuns % kArmCount ? 1 : 0);
  }
  int started = 0;
  bool budget_spent = false;
  bool publish_failed = false;
  for (int index = 1; index <= kRuns; ++index) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::steady_clock::now() - loop_started_at)
                             .count();
    if (elapsed >= kTotalBudgetSeconds) {
      budget_spent = true;
      print_line("MEASURE hop-distribution stopped_early planned=" +
                 std::to_string(kRuns) +
                 " completed=" + std::to_string(started) + " loop_budget_s=" +
                 std::to_string(kTotalBudgetSeconds) +
                 ": partial sample of a slow runner, not a failure");
      break;
    }
    const int slot = (index - 1) % kArmCount;
    const arm which = arms[slot];
    const auto run_started_at = std::chrono::steady_clock::now();
    const run_result result = run_once(index, which);
    arm_totals& arm_total = totals[slot];
    arm_total.wall_ms += std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - run_started_at)
                             .count();
    if (!result.published) {
      publish_failed = true;
      break;
    }
    ++started;
    ++arm_total.completed;
    if (result.settled) {
      ++arm_total.settled;
    }
    if (result.controller_requested_only || result.navigation_requested_only) {
      ++arm_total.request_only;
    }
    arm_total.environment.add(result.environment_ms);
    arm_total.controller.add(result.controller_ms);
    arm_total.navigation.add(result.navigation_ms);
    if (result.total_ms >= 0) {
      if (arm_total.min_total < 0 || result.total_ms < arm_total.min_total) {
        arm_total.min_total = result.total_ms;
      }
      if (result.total_ms > arm_total.max_total) {
        arm_total.max_total = result.total_ms;
      }
    }
  }

  // The exit code answers one question: did a start fail? A start that never
  // published, or one that published and never settled, is a failure of the
  // thing under measurement and fails the process. An arm that is short of its
  // planned count only because the loop budget ran out is not - that is the
  // runner's speed, and the partial line above plus planned/completed on every
  // arm already say so in the log. Failing on it made a slow runner look like a
  // product defect and cost a PR a night (run 49202060173, 47 of 48 starts).
  bool failed = publish_failed;
  for (int slot = 0; slot < kArmCount; ++slot) {
    print_arm_distribution(totals[slot], arm_label(arms[slot]));
    failed = failed || totals[slot].settled != totals[slot].completed;
  }
  if (budget_spent) {
    print_line("MEASURE hop-distribution partial_sample planned=" +
               std::to_string(kRuns) +
               " completed=" + std::to_string(started) +
               " verdict=" + (failed ? "failed" : "not_a_failure"));
  }

  // Last, and deliberately: the JUnit capture holds one budget of characters
  // per testcase, not one line, so a long line printed first consumes the space
  // the hop numbers need (run 49080062962: the 300-character line arrived whole
  // and every hop line after it was gone). The hop lines come first for that
  // reason; this one is the experiment, and it may be the line that gets cut.
  print_line("MEASURE probe-line chars=" + std::to_string(kProbeLineChars) +
             " " + std::string(kProbeLineChars, 'x'));
  write_report();
  return failed ? 1 : 0;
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
