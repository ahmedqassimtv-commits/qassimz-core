// qcore::security secret-leak regression tests (Phase 05 PR 2, amendment 4).
//
// Constructs a 31-byte canary secret dynamically on the heap (never stored as
// a plaintext literal in .rdata), exercises security error paths, logging,
// breadcrumbs, and write_crash_report(), and asserts zero canary bytes appear
// in any error message, breadcrumb snapshot, or crash report JSON.
//
// Real Windows .dmp crash-dump scanning is performed by the dedicated
// subprocess CTest `security-secret-leak-dump-canary`
// (tests/secret_leak_crash_probe.cpp + tests/verify_secret_leak_dump.cmake).
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/diagnostics.hpp"
#include "qcore/logging.hpp"
#include "qcore/security/authenticode.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/security/ipc_identity.hpp"
#include "qcore/security/secret_buffer.hpp"
#include "qcore/security/signature.hpp"

namespace {

using qcore::security::dpapi_protect;
using qcore::security::dpapi_unprotect;
using qcore::security::evaluate_revocation_policy;
using qcore::security::in_memory_rollback_guard;
using qcore::security::pipe_client_identity;
using qcore::security::revocation_check_outcome;
using qcore::security::revocation_policy_input;
using qcore::security::secret_buffer;
using qcore::security::secure_zero;
using qcore::security::sha256;
using qcore::security::signed_payload_request;
using qcore::security::verify_pinned_payload;

// XOR-0x5A encoded 31-byte canary so the plaintext never sits in .rdata.
constexpr std::array<std::uint8_t, 31> kEncodedCanary = {
    0x0BU, 0x1BU, 0x09U, 0x09U, 0x13U, 0x17U, 0x00U, 0x77U,
    0x19U, 0x1BU, 0x14U, 0x1BU, 0x08U, 0x03U, 0x77U, 0x63U,
    0x1CU, 0x6EU, 0x1BU, 0x6DU, 0x19U, 0x68U, 0x1FU, 0x6BU,
    0x18U, 0x62U, 0x1EU, 0x6CU, 0x6AU, 0x69U, 0x6FU,
};

qcore::result<secret_buffer> make_canary_secret() {
  std::vector<std::uint8_t> decoded(kEncodedCanary.size());
  for (std::size_t i = 0; i < kEncodedCanary.size(); ++i) {
    decoded[i] = static_cast<std::uint8_t>(kEncodedCanary[i] ^ 0x5AU);
  }
  auto buf = secret_buffer::from_bytes(decoded);
  secure_zero(decoded.data(), decoded.size());
  return buf;
}

bool contains_bytes(std::string_view haystack,
                    std::span<const std::uint8_t> needle) {
  if (needle.empty() || haystack.size() < needle.size()) {
    return false;
  }
  const std::string_view needle_view(
      reinterpret_cast<const char*>(needle.data()), needle.size());
  return haystack.find(needle_view) != std::string_view::npos;
}

struct leak_temp_file {
  std::filesystem::path path;
  explicit leak_temp_file(const char* name)
      : path(std::filesystem::temp_directory_path() / name) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
  ~leak_temp_file() noexcept {
    try {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    } catch (...) {
      std::fprintf(stderr, "leak_temp_file: cleanup threw an exception\n");
    }
  }
  leak_temp_file(const leak_temp_file&) = delete;
  leak_temp_file& operator=(const leak_temp_file&) = delete;
  leak_temp_file(leak_temp_file&&) = delete;
  leak_temp_file& operator=(leak_temp_file&&) = delete;
};

TEST(SecuritySecretLeakTest, ZeroCanaryBytesInErrorsBreadcrumbsAndCrashReport) {
  auto canary_res = make_canary_secret();
  ASSERT_TRUE(canary_res.has_value());
  const secret_buffer canary = std::move(canary_res).take_value();
  ASSERT_EQ(canary.size(), kEncodedCanary.size());

  // Exercise crypto, DPAPI, signature, revocation, and IPC error paths.
  const auto hash_res = sha256(canary.bytes());
  ASSERT_TRUE(hash_res.has_value());

  const auto dpapi_res = dpapi_protect(canary.bytes());
  std::vector<std::string> error_texts;
  if (!dpapi_res.has_value()) {
    error_texts.push_back(dpapi_res.error().to_string());
  } else {
    auto unprot = dpapi_unprotect(dpapi_res.value());
    ASSERT_TRUE(unprot.has_value());
    const secret_buffer round_trip = std::move(unprot).take_value();
    EXPECT_EQ(round_trip.size(), canary.size());
  }

  const std::array<std::uint8_t, 4> bad_env{'B', 'A', 'D', '!'};
  const auto bad_dpapi = dpapi_unprotect(bad_env);
  ASSERT_FALSE(bad_dpapi.has_value());
  error_texts.push_back(bad_dpapi.error().to_string());

  const in_memory_rollback_guard guard;
  const std::array<std::uint8_t, 64> dummy_sig{};
  const auto sig_err = verify_pinned_payload(
      signed_payload_request{"manifest", canary.bytes(), dummy_sig, 1ULL},
      guard);
  ASSERT_FALSE(sig_err.has_value());
  error_texts.push_back(sig_err.error().to_string());

  const auto rev_warn = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::offline_unavailable, 1750000000LL,
      1750000000LL - 100LL, 30LL * 24LL * 3600LL});
  ASSERT_TRUE(rev_warn.has_value());

  const auto id_err = qcore::security::decide_pipe_client(
      pipe_client_identity{1234U, true, false}, 1234U);
  ASSERT_FALSE(id_err.has_value());
  error_texts.push_back(id_err.error().to_string());

  // Register canary with logger redaction and ensure even accidental log calls
  // redact it before entering the breadcrumb ring.
  auto& log = qcore::logging::logger::instance();
  {
    std::string tmp_secret(
        reinterpret_cast<const char*>(canary.bytes().data()), canary.size());
    log.add_secret(tmp_secret);
    log.warning("diagnostic-check token=" + tmp_secret, "qcore.security.test");
    secure_zero(tmp_secret.data(), tmp_secret.size());
  }
  static_cast<void>(log.flush());

  // 1. Assert zero canary bytes in every collected security error message.
  for (const std::string& text : error_texts) {
    EXPECT_FALSE(contains_bytes(text, canary.bytes()))
        << "canary secret leaked into error text: " << text;
  }

  // 2. Assert zero canary bytes in the breadcrumb snapshot ring.
  std::array<qcore::logging::breadcrumb_snapshot, 32> snaps{};
  const std::size_t count = log.copy_recent_breadcrumbs(snaps);
  ASSERT_GT(count, 0U);
  for (std::size_t i = 0; i < count; ++i) {
    EXPECT_FALSE(contains_bytes(snaps[i].message, canary.bytes()))
        << "canary secret leaked into breadcrumb message";
    EXPECT_FALSE(contains_bytes(snaps[i].source, canary.bytes()))
        << "canary secret leaked into breadcrumb source";
  }

  // 3. Write a crash report JSON (capturing live breadcrumbs) and assert zero
  //    canary bytes appear anywhere in the report.
  leak_temp_file report_file("qassimz-secret-leak-report.json");
  qcore::diagnostics::crash_report report;
  report.exception_code_hex = "0xC0000005";
  report.dump_written = false;
  report.breadcrumbs = log.recent_breadcrumbs(32);
  const auto written =
      qcore::diagnostics::write_crash_report(report_file.path, report);
  ASSERT_TRUE(written.has_value()) << written.error().to_string();

  std::ifstream in(report_file.path, std::ios::binary);
  ASSERT_TRUE(in.good());
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string report_json = ss.str();
  ASSERT_FALSE(report_json.empty());
  EXPECT_FALSE(contains_bytes(report_json, canary.bytes()))
      << "canary secret leaked into crash report JSON";
}

}  // namespace
