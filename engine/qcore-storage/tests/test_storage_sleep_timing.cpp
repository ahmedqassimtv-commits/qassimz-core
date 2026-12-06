// Phase 06 Step 4 item 4.4 — real wall-clock timing.
//
// Phase 05 §9 kept "real sleep_ms timing" open because every existing
// assertion observed the injected backend (attempt counts and the recorded
// sleep vector) instead of the clock. These two tests close the wall-clock
// half of that gap on an ordinary hosted runner:
//
//   1. the production backend's sleep_ms really waits;
//   2. the production retry path really sleeps between replace attempts when
//      the destination is genuinely held open.
//
// What they deliberately do NOT claim: accuracy or precision. Windows' default
// timer granularity is 15.6 ms and a shared 4-vCPU runner can deschedule the
// thread, so every upper bound here is a sanity ceiling an order of magnitude
// wide and every lower bound is one sleep_for guarantees. The real Defender
// on-access lock (GAP-02) is still not reproduced: an open handle has the same
// failure shape, not the same source.
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "io_backend.hpp"
#include "qcore/storage/atomic_file.hpp"

namespace {

using qcore::storage::atomic_write_options;
using steady = std::chrono::steady_clock;

std::int64_t ms_since(steady::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(steady::now() -
                                                              start)
      .count();
}

std::span<const std::uint8_t> bytes_of(const std::string& text) {
  return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// duration_cast truncates: 99.9 ms of sleep must not read as 99 and fail a
// lower bound. A no-op sleep returns in microseconds and still fails it.
constexpr std::int64_t kCastSlackMs = 2;

class SleepTimingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-sleep-timing-" +
            std::to_string(::testing::UnitTest::GetInstance()
                               ->current_test_info()
                               ->line()));
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }
  std::filesystem::path dir_;
};

TEST_F(SleepTimingTest, ProductionBackendSleepWaitsAtLeastTheRequest) {
  constexpr int kSleepMs = 100;
  std::vector<std::int64_t> samples;
  samples.reserve(5);
  for (int i = 0; i < 5; ++i) {
    const auto start = steady::now();
    qcore::storage::detail::default_io_backend().sleep_ms(kSleepMs);
    const std::int64_t took = ms_since(start);
    EXPECT_GE(took, kSleepMs - kCastSlackMs)
        << "sleep_ms(" << kSleepMs << ") returned early on iteration " << i;
    samples.push_back(took);
  }
  std::sort(samples.begin(), samples.end());
  const std::int64_t median = samples[samples.size() / 2];
  // Sanity ceiling only (3x): catches a backend that sleeps an order of
  // magnitude too long, wide enough for 15.6 ms granularity plus a
  // descheduled thread on a loaded runner.
  EXPECT_LE(median, 3 * kSleepMs);
}

TEST_F(SleepTimingTest, AtomicReplaceRetrySleepsRealTimeUnderARealLock) {
  const auto target = dir_ / "settings.json";
  ASSERT_TRUE(
      qcore::storage::write_file_atomic(target, bytes_of("old"), {}).has_value());

  // A holder that refuses FILE_SHARE_DELETE: MoveFileExW cannot replace the
  // target while it is open — the same failure shape a Defender on-access
  // scan produces (ERROR_ACCESS_DENIED / ERROR_SHARING_VIOLATION) without
  // needing Defender itself.
  const HANDLE holder =
      ::CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  ASSERT_NE(holder, INVALID_HANDLE_VALUE) << "CreateFileW " << ::GetLastError();

  atomic_write_options options;
  options.first_backoff_ms = 100;
  options.max_backoff_ms = 100;
  options.max_replace_attempts = 25;
  options.max_access_denied_attempts = 25;

  std::thread closer([&holder] {
    std::this_thread::sleep_for(std::chrono::milliseconds{600});
    ::CloseHandle(holder);
  });

  const auto start = steady::now();
  const auto written =
      qcore::storage::write_file_atomic(target, bytes_of("new"), options);
  const std::int64_t took = ms_since(start);
  closer.join();

  ASSERT_TRUE(written.has_value()) << written.error().to_string();
  // The destination was open when attempt 1 ran, so attempt 1 always failed
  // and the loop slept first_backoff_ms before attempt 2: the elapsed time
  // cannot be shorter than one real backoff sleep.
  EXPECT_GE(took, options.first_backoff_ms - kCastSlackMs)
      << "replace retried without spending real time";
  EXPECT_EQ(read_file(target), "new");
}

}  // namespace

#endif  // _WIN32
