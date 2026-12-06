// Persistent rollback/revocation store tests (Phase 05 PR 4, D7; hardened in
// Commit 5a: SEC-05, SEC-06, SEC-12, SEC-13, SEC-14, SEC-15).
// Runs portable tests on Linux via internal rollback_store_internal.hpp hooks
// and real DPAPI round-trips on Windows.
#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "io_backend_fake.hpp"
#include "qcore/error.hpp"
#include "qcore/security/authenticode.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/secret_buffer.hpp"
#include "qcore/security/signature.hpp"
#include "qcore/storage/errors.hpp"
#include "qcore/storage/rollback_store.hpp"
#include "rollback_store_internal.hpp"
#include "store_file_lock.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
#include "qcore/security/dpapi.hpp"
#endif

namespace {

using qcore::storage::kMaxRollbackStoreBytes;
using qcore::storage::persistent_rollback_guard;
using qcore::storage::detail::rollback_store_hooks;
using qcore::storage::detail::scoped_rollback_store_hooks;
namespace errors = qcore::storage::errors;
namespace security_errors = qcore::security::errors;

std::atomic<int> g_zero_calls{0};
std::atomic<int> g_unprotect_calls{0};
std::atomic<bool> g_fail_protect{false};

void counting_zero(void* ptr, std::size_t size) noexcept {
  g_zero_calls.fetch_add(1, std::memory_order_relaxed);
  qcore::security::secure_zero(ptr, size);
}

qcore::result<std::vector<std::uint8_t>> fake_protect(
    std::span<const std::uint8_t> plaintext) {
  if (g_fail_protect.load(std::memory_order_acquire)) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        security_errors::kSecurityDpapiFailed, "simulated protect failure",
        "storage.rollback_store.test"));
  }
  std::vector<std::uint8_t> out;
  out.reserve(4U + plaintext.size());
  out.push_back('T');
  out.push_back('S');
  out.push_back('T');
  out.push_back('1');
  out.insert(out.end(), plaintext.begin(), plaintext.end());
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

qcore::result<qcore::security::secret_buffer> fake_unprotect(
    std::span<const std::uint8_t> envelope) {
  g_unprotect_calls.fetch_add(1, std::memory_order_relaxed);
  if (envelope.size() < 4U || envelope[0] != 'T' || envelope[1] != 'S' ||
      envelope[2] != 'T' || envelope[3] != '1') {
    return qcore::result<qcore::security::secret_buffer>::err(qcore::make_error(
        security_errors::kSecurityEnvelopeInvalid, "bad test envelope",
        "storage.rollback_store.test"));
  }
  return qcore::security::secret_buffer::from_bytes(envelope.subspan(4U));
}

class RollbackStoreTest : public ::testing::Test {
 protected:
  void SetUp() override {
    g_zero_calls.store(0, std::memory_order_relaxed);
    g_unprotect_calls.store(0, std::memory_order_relaxed);
    g_fail_protect.store(false, std::memory_order_relaxed);
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-rollback-" +
            std::string(::testing::UnitTest::GetInstance()
                            ->current_test_info()
                            ->name()));
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
    std::filesystem::create_directories(dir_);
    path_ = dir_ / "rollback-state.qsec";
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  std::filesystem::path dir_;
  std::filesystem::path path_;
};

TEST_F(RollbackStoreTest, MissingFileIsFirstRun) {
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
  auto seen = guard->highest_seen("update");
  ASSERT_TRUE(seen.has_value());
  EXPECT_EQ(seen.value(), 0U);
  EXPECT_EQ(guard->last_revocation_check(), 0);
}

TEST_F(RollbackStoreTest, InvalidPayloadTypeIdRejected) {
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
  EXPECT_FALSE(guard->highest_seen("has space").has_value());
  EXPECT_FALSE(guard->record_seen("", 1).has_value());
  EXPECT_EQ(guard->record_seen("bad/id", 1).error().code,
            qcore::errors::kInvalidArgument);
}

TEST_F(RollbackStoreTest, CorruptFileFailsClosed) {
  std::ofstream output(path_, std::ios::binary);
  output << "not a dpapi envelope at all";
  output.close();
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  // D-20: the store fails closed with the security layer's own
  // classification. A blob that is not a DPAPI envelope comes back as
  // kSecurityEnvelopeInvalid, and that is propagated unchanged, not
  // rewritten as corruption - reporting an access-shaped failure as
  // corrupt would send the user down the destructive recovery path.
  EXPECT_EQ(opened.error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);
  // The corrupt file must not have been reinitialized.
  std::ifstream input(path_, std::ios::binary);
  const std::string content((std::istreambuf_iterator<char>(input)),
                            std::istreambuf_iterator<char>());
  EXPECT_EQ(content, "not a dpapi envelope at all");
}

TEST_F(RollbackStoreTest, OpenUnderRegularFileParentFailsClosedSec12) {
  // SEC-12: path under a regular file (ENOTDIR) must fail closed with
  // kStorageIoFailed rather than returning an empty first-run state.
  const std::filesystem::path blocker = dir_ / "regular_file";
  {
    std::ofstream out(blocker, std::ios::binary);
    out << "not a directory";
  }
  auto opened = persistent_rollback_guard::open(blocker / "rollback.qsec");
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageIoFailed);
}

TEST_F(RollbackStoreTest, OversizedStoreFileRejectedBeforeReadSec13) {
  // SEC-13: files larger than kMaxRollbackStoreBytes (1 MiB) must be rejected
  // before reading into memory or invoking decryption.
  rollback_store_hooks hooks;
  hooks.unprotect_fn = &fake_unprotect;
  const scoped_rollback_store_hooks scoped(hooks);

  {
    std::ofstream out(path_, std::ios::binary);
    const std::string block(65536U, 'A');
    const std::size_t total = kMaxRollbackStoreBytes + 1U;
    std::size_t written = 0;
    while (written < total) {
      const std::size_t n =
          (total - written < block.size()) ? (total - written) : block.size();
      out.write(block.data(), static_cast<std::streamsize>(n));
      written += n;
    }
  }

  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageIoFailed);
  EXPECT_EQ(g_unprotect_calls.load(), 0);
}

#if !defined(_WIN32)
TEST_F(RollbackStoreTest, SymlinkStoreFileRejectedBeforeReadSec13) {
  // SEC-13: symlinks/reparse points must be rejected before reading.
  rollback_store_hooks hooks;
  hooks.unprotect_fn = &fake_unprotect;
  const scoped_rollback_store_hooks scoped(hooks);

  const std::filesystem::path target = dir_ / "real-target.qsec";
  {
    std::ofstream out(target, std::ios::binary);
    out << "TST1{\"versions\":{},\"last_revocation_check\":0}";
  }
  std::filesystem::create_symlink(target, path_);

  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code,
            security_errors::kSecurityReparsePointRejected);
  EXPECT_EQ(g_unprotect_calls.load(), 0);
}
#endif

TEST_F(RollbackStoreTest, RevocationTimestampAboveExactJsonIntegerRejectedSec15) {
  // SEC-15: record_revocation_check must reject timestamps > 2^53 - 1 with
  // kInvalidArgument, matching record_seen.
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);

  constexpr std::int64_t kTooLarge = 9007199254740992LL;  // 2^53
  auto res = guard->record_revocation_check(kTooLarge);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(guard->last_revocation_check(), 0);
}

TEST_F(RollbackStoreTest, PlaintextAndPersistJsonZeroedOnSuccessAndFailureSec14) {
  // SEC-14: both persist() JSON and open() decrypted plaintext buffers must be
  // zeroed via scope_exit on both success and failure paths.
  rollback_store_hooks hooks;
  hooks.zero_fn = &counting_zero;
  hooks.protect_fn = &fake_protect;
  hooks.unprotect_fn = &fake_unprotect;
  const scoped_rollback_store_hooks scoped(hooks);

  // 1. persist() success path zeroes serialized JSON.
  {
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    auto guard = std::move(opened).take_value();
    g_zero_calls.store(0);
    ASSERT_TRUE(guard->record_seen("update", 1U).has_value());
    EXPECT_GT(g_zero_calls.load(), 0);
  }

  // 2. persist() failure path still zeroes serialized JSON.
  {
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    auto guard = std::move(opened).take_value();
    g_zero_calls.store(0);
    g_fail_protect.store(true);
    auto failed = guard->record_seen("update", 2U);
    g_fail_protect.store(false);
    ASSERT_FALSE(failed.has_value());
    EXPECT_GT(g_zero_calls.load(), 0);
    // Rolled back in memory on persist failure.
    auto seen = guard->highest_seen("update");
    ASSERT_TRUE(seen.has_value());
    EXPECT_EQ(seen.value(), 1U);
  }

  // 3. open() success path zeroes decrypted plaintext.
  {
    g_zero_calls.store(0);
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    EXPECT_GT(g_zero_calls.load(), 0);
  }

  // 4. open() failure path (corrupt JSON inside valid envelope) still zeroes
  // decrypted plaintext.
  {
    std::ofstream out(path_, std::ios::binary | std::ios::trunc);
    out << "TST1{not valid json";
  }
  g_zero_calls.store(0);
  auto corrupt_open = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(corrupt_open.has_value());
  EXPECT_EQ(corrupt_open.error().code, errors::kStorageCorrupt);
  EXPECT_GT(g_zero_calls.load(), 0);
}

TEST_F(RollbackStoreTest, PersistentRestartRejectsOlderVersionSec06) {
  // SEC-06: after restart (reopen), older or equal versions must be rejected.
  rollback_store_hooks hooks;
  hooks.protect_fn = &fake_protect;
  hooks.unprotect_fn = &fake_unprotect;
  const scoped_rollback_store_hooks scoped(hooks);

  {
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    auto guard = std::move(opened).take_value();
    ASSERT_TRUE(guard->record_seen("manifest", 5U).has_value());
    ASSERT_TRUE(guard->record_revocation_check(1700000000LL).has_value());
  }

  auto reopened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(reopened.has_value());
  auto guard = std::move(reopened).take_value();
  auto equal = guard->record_seen("manifest", 5U);
  ASSERT_FALSE(equal.has_value());
  EXPECT_EQ(equal.error().code, security_errors::kSecurityRollbackRejected);
  auto older = guard->record_seen("manifest", 4U);
  ASSERT_FALSE(older.has_value());
  EXPECT_EQ(older.error().code, security_errors::kSecurityRollbackRejected);
  EXPECT_TRUE(guard->record_seen("manifest", 6U).has_value());
  EXPECT_EQ(guard->last_revocation_check(), 1700000000LL);
}

TEST_F(RollbackStoreTest, D40_RecordSeenVersionZeroIsInvalidArgument) {
  // F-01: the persistent guard classifies version 0 as malformed
  // (kInvalidArgument, matching verify/D-40) even on a fresh store
  // where current == 0; a genuine regression keeps the rollback
  // code. Pre-fix, version 0 on a fresh store took the
  // version <= current path and reported kSecurityRollbackRejected.
  rollback_store_hooks hooks;
  hooks.protect_fn = &fake_protect;
  hooks.unprotect_fn = &fake_unprotect;
  const scoped_rollback_store_hooks scoped(hooks);

  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();
  const auto zero = guard->record_seen("manifest", 0U);
  ASSERT_FALSE(zero.has_value());
  EXPECT_EQ(zero.error().code, qcore::errors::kInvalidArgument);

  ASSERT_TRUE(guard->record_seen("manifest", 5U).has_value());
  const auto zero_after = guard->record_seen("manifest", 0U);
  ASSERT_FALSE(zero_after.has_value());
  EXPECT_EQ(zero_after.error().code, qcore::errors::kInvalidArgument);
  const auto regression = guard->record_seen("manifest", 3U);
  ASSERT_FALSE(regression.has_value());
  EXPECT_EQ(regression.error().code,
            security_errors::kSecurityRollbackRejected);
}

TEST_F(RollbackStoreTest, D35_VerifySeesCommittedVersion) {
  // D-35: highest_seen must observe a version another live instance
  // committed, without reopening. Before the fix the verify-only
  // instance answered from its stale in-memory counter.
  rollback_store_hooks hooks;
  hooks.protect_fn = &fake_protect;
  hooks.unprotect_fn = &fake_unprotect;
  const scoped_rollback_store_hooks scoped(hooks);

  auto opened_a = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened_a.has_value());
  auto guard_a = std::move(opened_a).take_value();
  auto opened_b = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened_b.has_value());
  auto guard_b = std::move(opened_b).take_value();

  ASSERT_TRUE(guard_a->record_seen("manifest", 5U).has_value());

  auto seen = guard_b->highest_seen("manifest");
  ASSERT_TRUE(seen.has_value());
  EXPECT_EQ(seen.value(), 5U);
}

TEST_F(RollbackStoreTest, ConcurrentThreadsAndTwoInstancesLoseNoUpdatesSec05Sec06) {
  // SEC-05 extension & SEC-06: concurrent threads on one guard AND two
  // separate guard instances on the same file must not lose updates.
  rollback_store_hooks hooks;
  hooks.protect_fn = &fake_protect;
  hooks.unprotect_fn = &fake_unprotect;
  const scoped_rollback_store_hooks scoped(hooks);

  // Part A: 4 threads concurrently recording distinct keys on one guard.
  {
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    auto guard = std::move(opened).take_value();

    std::atomic<bool> start{false};
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int i = 0; i < 4; ++i) {
      threads.emplace_back([&, i]() {
        while (!start.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
        const std::string key = "worker." + std::to_string(i);
        for (std::uint64_t v = 1; v <= 3; ++v) {
          ASSERT_TRUE(guard->record_seen(key, v).has_value());
        }
      });
    }
    start.store(true, std::memory_order_release);
    for (auto& th : threads) {
      th.join();
    }
  }

  // Part B: two independent guard instances opened on the same file.
  {
    auto a_res = persistent_rollback_guard::open(path_);
    auto b_res = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(a_res.has_value());
    ASSERT_TRUE(b_res.has_value());
    auto guard_a = std::move(a_res).take_value();
    auto guard_b = std::move(b_res).take_value();

    ASSERT_TRUE(guard_a->record_seen("alpha", 3U).has_value());
    ASSERT_TRUE(guard_b->record_seen("beta", 7U).has_value());
    // guard_b trying to replay alpha=3 must fail after reloading disk state.
    auto replay = guard_b->record_seen("alpha", 3U);
    ASSERT_FALSE(replay.has_value());
    EXPECT_EQ(replay.error().code, security_errors::kSecurityRollbackRejected);
  }

  // Verify all updates survived on disk.
  auto verify_res = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(verify_res.has_value());
  auto verify = std::move(verify_res).take_value();
  for (int i = 0; i < 4; ++i) {
    const auto seen = verify->highest_seen("worker." + std::to_string(i));
    ASSERT_TRUE(seen.has_value());
    EXPECT_EQ(seen.value(), 3U);
  }
  EXPECT_EQ(verify->highest_seen("alpha").value(), 3U);
  EXPECT_EQ(verify->highest_seen("beta").value(), 7U);
}

TEST_F(RollbackStoreTest, ProductionKeyRejectsBadSignatureWithPersistentGuardSec05) {
  // SEC-05 ceremony completed 2026-12-04: the production key is
  // pinned, so an all-zero signature is a plain signature mismatch
  // even when paired with persistent_rollback_guard, and nothing
  // is applied or recorded.
  ASSERT_TRUE(qcore::security::is_production_signing_key_configured());
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();

  const std::array<std::uint8_t, 4> payload{1, 2, 3, 4};
  const std::array<std::uint8_t, 64> sig{};
  const qcore::security::signed_payload_request req{"manifest", payload, sig,
                                                    1ULL};

  const auto verified = qcore::security::verify_pinned_payload(req, *guard);
  ASSERT_FALSE(verified.has_value());
  EXPECT_EQ(verified.error().code, security_errors::kSecuritySignatureInvalid);

  bool applied = false;
  const auto committed = qcore::security::verify_and_commit_pinned_payload(
      req, *guard, [&applied] {
        applied = true;
        return qcore::result<void>::ok();
      });
  ASSERT_FALSE(committed.has_value());
  EXPECT_EQ(committed.error().code, security_errors::kSecuritySignatureInvalid);
  EXPECT_FALSE(applied);
  EXPECT_EQ(guard->highest_seen("manifest").value(), 0U);
}

#if defined(_WIN32)

TEST_F(RollbackStoreTest, RoundTripAcrossInstances) {
  {
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    auto guard = std::move(opened).take_value();
    ASSERT_TRUE(guard != nullptr);
    ASSERT_TRUE(guard->record_seen("update", 5).has_value());
    ASSERT_TRUE(guard->record_seen("config", 2).has_value());
    ASSERT_TRUE(guard->record_revocation_check(1700000000).has_value());
  }
  auto reopened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().to_string();
  auto guard = std::move(reopened).take_value();
  auto update = guard->highest_seen("update");
  ASSERT_TRUE(update.has_value());
  EXPECT_EQ(update.value(), 5U);
  auto config = guard->highest_seen("config");
  ASSERT_TRUE(config.has_value());
  EXPECT_EQ(config.value(), 2U);
  EXPECT_EQ(guard->last_revocation_check(), 1700000000);
}

TEST_F(RollbackStoreTest, NonIncreasingVersionsRejected) {
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
  ASSERT_TRUE(guard->record_seen("update", 5).has_value());
  auto equal = guard->record_seen("update", 5);
  ASSERT_FALSE(equal.has_value());
  EXPECT_EQ(equal.error().code, security_errors::kSecurityRollbackRejected);
  auto lower = guard->record_seen("update", 4);
  ASSERT_FALSE(lower.has_value());
  EXPECT_EQ(lower.error().code, security_errors::kSecurityRollbackRejected);
  auto seen = guard->highest_seen("update");
  ASSERT_TRUE(seen.has_value());
  EXPECT_EQ(seen.value(), 5U);
}

// D-19: the timestamp is last-write-wins. A forward clock
// excursion must not wedge offline verification permanently:
// after recording T, recording the corrected T-3600 succeeds,
// and policy evaluation at now=T-3600 is a normal stale/age
// decision, not a wedge.
TEST_F(RollbackStoreTest, RevocationTimestampLastWriteWins) {
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
  constexpr std::int64_t kT = 1700000000;
  ASSERT_TRUE(guard->record_revocation_check(kT).has_value());
  EXPECT_EQ(guard->last_revocation_check(), kT);
  // The corrective (lower) write succeeds and persists.
  EXPECT_TRUE(guard->record_revocation_check(kT - 3600).has_value());
  EXPECT_EQ(guard->last_revocation_check(), kT - 3600);
  EXPECT_TRUE(guard->record_revocation_check(kT - 3600).has_value());
  EXPECT_FALSE(guard->record_revocation_check(-1).has_value());

  // Policy at the corrected clock: offline with age 0 is inside
  // the grace window (not wedged); a clock still behind the
  // stored value fails closed as RevocationStale.
  qcore::security::revocation_policy_input input;
  input.outcome = qcore::security::revocation_check_outcome::offline_unavailable;
  input.last_success_utc_seconds = guard->last_revocation_check();
  input.now_utc_seconds = kT - 3600;
  input.max_offline_age_seconds = 30LL * 24 * 3600;
  EXPECT_TRUE(qcore::security::evaluate_revocation_policy(input).has_value());
  input.now_utc_seconds = kT - 7200;
  const auto behind = qcore::security::evaluate_revocation_policy(input);
  ASSERT_FALSE(behind.has_value());
  EXPECT_EQ(behind.error().code,
            qcore::security::errors::kSecurityRevocationStale);
}

TEST_F(RollbackStoreTest, UnknownJsonKeyRejected) {
  const std::string json =
      R"({"versions":{},"last_revocation_check":0,"surprise":1})";
  auto envelope = qcore::security::dpapi_protect(
      {reinterpret_cast<const std::uint8_t*>(json.data()), json.size()});
  ASSERT_TRUE(envelope.has_value()) << envelope.error().to_string();
  std::ofstream output(path_, std::ios::binary);
  output.write(reinterpret_cast<const char*>(envelope.value().data()),
               static_cast<std::streamsize>(envelope.value().size()));
  output.close();
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageCorrupt);
}

TEST_F(RollbackStoreTest, TamperedEnvelopeFailsClosed) {
  {
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    auto guard = std::move(opened).take_value();
    ASSERT_TRUE(guard != nullptr);
    ASSERT_TRUE(guard->record_seen("update", 1).has_value());
  }
  std::ifstream input(path_, std::ios::binary);
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                  std::istreambuf_iterator<char>());
  input.close();
  ASSERT_GT(bytes.size(), 20U);
  bytes[bytes.size() - 1] ^= 0xFF;
  std::ofstream output(path_, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  output.close();
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageCorrupt);
}

#endif  // _WIN32

// Catches the lock-retry sequence drifting (wrong attempt budget,
// wrong sleep, wrong error at exhaustion) — the sequence the
// production acquire runs against a contended rollback store.
// Asserted through the injected fake backend (Step 4.5a): no real
// sleeping, exact attempt and sleep values.
TEST_F(RollbackStoreTest, LockRetrySequenceThroughFakeBackend) {
  qcore::storage::tests::fake_io_backend backend;
  backend.lock_failures_before_success = 3;
  auto acquired =
      qcore::storage::detail::store_file_lock::acquire(path_, backend);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().to_string();
  EXPECT_EQ(backend.lock_attempts, 4);
  EXPECT_EQ(backend.sleeps_ms, (std::vector<int>{5, 5, 5}));
}

TEST_F(RollbackStoreTest, LockRetryExhaustionNamesAlreadyRunning) {
  qcore::storage::tests::fake_io_backend backend;
  backend.lock_contended = true;
  auto acquired =
      qcore::storage::detail::store_file_lock::acquire(path_, backend);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code, errors::kStorageAlreadyRunning);
  EXPECT_EQ(backend.lock_attempts, 100);
  ASSERT_EQ(backend.sleeps_ms.size(), 99U);
  for (const int slept : backend.sleeps_ms) {
    EXPECT_EQ(slept, 5);
  }
}

// Catches cross-process exclusion silently not working (e.g. the
// store lock degenerating to a per-process flag): a REAL second
// process (qcore-storage-lock-holder) holds the rollback store
// lock; this process contends it through the fake backend (real
// try_lock underneath, recorded sleeps instead of real ones) and
// must exhaust the retry budget with kStorageAlreadyRunning;
// after the holder exits, acquiring succeeds. The holder is
// stopped on every path so no orphan survives a red run.
TEST_F(RollbackStoreTest, RollbackLockExcludesSecondProcess) {
  const auto ready_file = dir_ / "holder-ready.txt";
  const std::string holder = QCORE_LOCK_HOLDER_PATH;
#if defined(_WIN32)
  // RAII handle ownership: every handle this test creates is closed
  // on every exit path (return, FAIL, exception), and no handle is
  // used before its producing call was checked.
  struct unique_handle {
    HANDLE value = nullptr;
    unique_handle() = default;
    explicit unique_handle(HANDLE h) noexcept : value(h) {}
    unique_handle(const unique_handle&) = delete;
    unique_handle& operator=(const unique_handle&) = delete;
    unique_handle(unique_handle&& other) noexcept : value(other.value) {
      other.value = nullptr;
    }
    unique_handle& operator=(unique_handle&& other) noexcept {
      if (this != &other) {
        reset();
        value = other.value;
        other.value = nullptr;
      }
      return *this;
    }
    ~unique_handle() { reset(); }
    void reset() noexcept {
      if (value != nullptr && value != INVALID_HANDLE_VALUE) {
        ::CloseHandle(value);
      }
      value = nullptr;
    }
    [[nodiscard]] HANDLE get() const noexcept { return value; }
    [[nodiscard]] bool valid() const noexcept {
      return value != nullptr && value != INVALID_HANDLE_VALUE;
    }
  };
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE raw_read = nullptr;
  HANDLE raw_write = nullptr;
  ASSERT_NE(::CreatePipe(&raw_read, &raw_write, &sa, 0), FALSE)
      << "CreatePipe failed: " << ::GetLastError();
  unique_handle stdin_read(raw_read);
  unique_handle stdin_write(raw_write);
  ASSERT_TRUE(stdin_read.valid() && stdin_write.valid());
  ASSERT_NE(
      ::SetHandleInformation(stdin_write.get(), HANDLE_FLAG_INHERIT, 0),
      FALSE)
      << "SetHandleInformation failed: " << ::GetLastError();
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = stdin_read.get();
  si.hStdOutput = ::GetStdHandle(STD_OUTPUT_HANDLE);
  si.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);
  ASSERT_TRUE(
      si.hStdOutput != nullptr && si.hStdOutput != INVALID_HANDLE_VALUE)
      << "GetStdHandle(STD_OUTPUT_HANDLE) failed";
  ASSERT_TRUE(
      si.hStdError != nullptr && si.hStdError != INVALID_HANDLE_VALUE)
      << "GetStdHandle(STD_ERROR_HANDLE) failed";
  PROCESS_INFORMATION pi{};
  const std::wstring command =
      L"\"" + std::filesystem::path(holder).wstring() + L"\" \"" +
      path_.wstring() + L"\" \"" + ready_file.wstring() + L"\"";
  std::vector<wchar_t> command_buffer(command.begin(), command.end());
  command_buffer.push_back(L'\0');
  const BOOL created = ::CreateProcessW(
      nullptr, command_buffer.data(), nullptr, nullptr, TRUE, 0,
      nullptr, nullptr, &si, &pi);
  stdin_read.reset();
  ASSERT_NE(created, FALSE) << "CreateProcessW failed: "
                            << ::GetLastError();
  unique_handle process_handle(pi.hProcess);
  unique_handle thread_handle(pi.hThread);
  bool holder_stopped = false;
  const auto stop_holder = [&]() {
    if (holder_stopped) {
      return;
    }
    holder_stopped = true;
    stdin_write.reset();
    if (process_handle.valid()) {
      if (::WaitForSingleObject(process_handle.get(), 10000) ==
          WAIT_TIMEOUT) {
        // The holder missed stdin EOF: terminate it so it cannot
        // survive to its own 60 s self-timeout, then wait for the
        // termination to land.
        const BOOL terminated =
            ::TerminateProcess(process_handle.get(), 1);
        EXPECT_NE(terminated, FALSE)
            << "TerminateProcess failed: " << ::GetLastError();
        ::WaitForSingleObject(process_handle.get(), 10000);
      }
    }
    thread_handle.reset();
    process_handle.reset();
  };
#else
  int pipe_fds[2];
  ASSERT_EQ(::pipe(pipe_fds), 0);
  const pid_t pid = ::fork();
  ASSERT_GE(pid, 0);
  if (pid == 0) {
    ::dup2(pipe_fds[0], STDIN_FILENO);
    ::close(pipe_fds[0]);
    ::close(pipe_fds[1]);
    ::execl(holder.c_str(), holder.c_str(), path_.c_str(),
            ready_file.c_str(), nullptr);
    ::_exit(127);
  }
  ::close(pipe_fds[0]);
  bool holder_stopped = false;
  const auto stop_holder = [&]() {
    if (holder_stopped) {
      return;
    }
    holder_stopped = true;
    ::close(pipe_fds[1]);
    int status = 0;
    ::waitpid(pid, &status, 0);
  };
#endif
  const auto ready_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds{15};
  while (!std::filesystem::exists(ready_file) &&
         std::chrono::steady_clock::now() < ready_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{25});
  }
  if (!std::filesystem::exists(ready_file)) {
    stop_holder();
    FAIL() << "lock holder never reported ready";
  }
  qcore::storage::tests::fake_io_backend backend;
  auto refused =
      qcore::storage::detail::store_file_lock::acquire(path_, backend);
  EXPECT_FALSE(refused.has_value());
  if (!refused.has_value()) {
    EXPECT_EQ(refused.error().code, errors::kStorageAlreadyRunning);
  }
  EXPECT_EQ(backend.lock_attempts, 100);
  EXPECT_EQ(backend.sleeps_ms.size(), 99U);
  stop_holder();
  auto reacquired =
      qcore::storage::detail::store_file_lock::acquire(path_, backend);
  ASSERT_TRUE(reacquired.has_value())
      << reacquired.error().to_string();
}

}  // namespace

// D-20: a store that cannot be unprotected because it belongs
// to another user / profile must surface kSecurityAccessDenied,
// not kStorageCorrupt — the diagnosis (and the recovery path
// offered) differs. Fake-backend seam: the real second-user
// case cannot run in CI.
TEST_F(RollbackStoreTest, UnprotectAccessDeniedIsNotCorrupt) {
  // Seed a valid store file first (fake DPAPI hooks: real DPAPI
  // is Windows-only).
  {
    rollback_store_hooks seed_hooks;
    seed_hooks.protect_fn = &fake_protect;
    seed_hooks.unprotect_fn = &fake_unprotect;
    const scoped_rollback_store_hooks seed_scoped(seed_hooks);
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    auto guard = std::move(opened).take_value();
    ASSERT_TRUE(guard->record_revocation_check(1700000000).has_value());
  }
  const auto denied = [](std::span<const std::uint8_t>) {
    return qcore::result<qcore::security::secret_buffer>::err(
        qcore::make_error(
            security_errors::kSecurityAccessDenied,
            "DPAPI blob belongs to another user", "qcore.security"));
  };
  rollback_store_hooks hooks;
  hooks.unprotect_fn = denied;
  const scoped_rollback_store_hooks scoped(hooks);
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code,
            security_errors::kSecurityAccessDenied);
  EXPECT_NE(opened.error().code, errors::kStorageCorrupt);
}

// D-20: a genuine DPAPI failure still maps to corrupt.
TEST_F(RollbackStoreTest, UnprotectDpapiFailureIsCorrupt) {
  // Seed a valid store file first (fake DPAPI hooks).
  {
    rollback_store_hooks seed_hooks;
    seed_hooks.protect_fn = &fake_protect;
    seed_hooks.unprotect_fn = &fake_unprotect;
    const scoped_rollback_store_hooks seed_scoped(seed_hooks);
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    auto guard = std::move(opened).take_value();
    ASSERT_TRUE(guard->record_revocation_check(1700000000).has_value());
  }
  const auto failed = [](std::span<const std::uint8_t>) {
    return qcore::result<qcore::security::secret_buffer>::err(
        qcore::make_error(security_errors::kSecurityDpapiFailed,
                          "CryptUnprotectData failed", "qcore.security"));
  };
  rollback_store_hooks hooks;
  hooks.unprotect_fn = failed;
  const scoped_rollback_store_hooks scoped(hooks);
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageCorrupt);
}
