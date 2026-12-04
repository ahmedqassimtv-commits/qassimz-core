// qassimz-smoke — GAP-02 manual smoke binary (Issue #26, phase 1).
//
// NOT a shipped product: a small console program the owner runs on a
// real Windows machine (standard user, Defender real-time protection
// ON, no exclusions) to prove two behaviors hosted CI cannot:
//   1. atomic_file's replace retry survives a real Defender
//      on-access lock (20 consecutive atomic settings writes).
//   2. DPAPI CurrentUser envelope write/read works under a
//      non-admin token.
//
// Output is pass/fail per step with error codes and durations.
// No secret material is ever printed: the DPAPI test value is a
// public constant and only the match result is reported.
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/security/dpapi.hpp"
#include "qcore/storage/atomic_file.hpp"

namespace {

int g_failures = 0;

void report(bool ok, const std::string& step, const std::string& detail) {
  std::printf("[%s] %s%s%s\n", ok ? "PASS" : "FAIL", step.c_str(),
              detail.empty() ? "" : " — ", detail.c_str());
  if (!ok) {
    ++g_failures;
  }
}

std::string error_text(const qcore::error& error) {
  return "error " + std::to_string(error.code) + ": " + error.message;
}

bool process_is_elevated() {
  HANDLE token = nullptr;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE) {
    return false;
  }
  TOKEN_ELEVATION elevation{};
  DWORD returned = 0;
  const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation,
                                      sizeof(elevation), &returned);
  CloseHandle(token);
  return ok != FALSE && elevation.TokenIsElevated != 0;
}

// Best-effort: reads Defender's real-time-monitoring disable flag.
// Returns "on", "off", or "unknown".
std::string defender_realtime_state() {
  DWORD value = 0;
  DWORD size = sizeof(value);
  const LSTATUS status = RegGetValueW(
      HKEY_LOCAL_MACHINE,
      L"SOFTWARE\\Microsoft\\Windows Defender\\Real-Time Protection",
      L"DisableRealtimeMonitoring", RRF_RT_REG_DWORD, nullptr, &value,
      &size);
  if (status != ERROR_SUCCESS) {
    return "unknown (registry value absent; default is on)";
  }
  return value == 0 ? "on" : "off";
}

std::vector<std::uint8_t> read_all(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in),
          std::istreambuf_iterator<char>()};
}

}  // namespace

int wmain() {
  std::printf("qassimz-smoke — GAP-02 manual smoke (Issue #26)\n");
  std::printf("elevated: %s (run as a standard user for a valid smoke)\n",
              process_is_elevated() ? "YES" : "no");
  std::printf("Defender real-time protection: %s\n",
              defender_realtime_state().c_str());

  std::error_code ec;
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path(ec) /
      ("qassimz-smoke-" +
       std::to_string(static_cast<unsigned long>(GetCurrentProcessId())));
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    std::printf("[FAIL] create work dir — %s\n", ec.message().c_str());
    return 1;
  }
  std::printf("work dir: %s\n", dir.string().c_str());

  // Step 1: 20 consecutive atomic settings writes (Defender lock
  // retry path). Each write is read back and compared.
  const std::filesystem::path settings = dir / "settings.json";
  long long worst_ms = 0;
  int write_failures = 0;
  for (int i = 1; i <= 20; ++i) {
    const std::string payload = "{\"smoke_iteration\":" +
                                std::to_string(i) +
                                ",\"padding\":\"" +
                                std::string(4096, 'x') + "\"}";
    const auto started = std::chrono::steady_clock::now();
    const auto written = qcore::storage::write_file_atomic(
        settings,
        {reinterpret_cast<const std::uint8_t*>(payload.data()),
         payload.size()});
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    worst_ms = elapsed > worst_ms ? elapsed : worst_ms;
    if (!written.has_value()) {
      ++write_failures;
      report(false, "atomic write #" + std::to_string(i),
             error_text(written.error()));
      continue;
    }
    const std::vector<std::uint8_t> back = read_all(settings);
    const bool match =
        back.size() == payload.size() &&
        std::equal(back.begin(), back.end(), payload.begin());
    if (!match) {
      ++write_failures;
      report(false, "atomic write #" + std::to_string(i),
             "read-back mismatch");
    }
  }
  report(write_failures == 0, "20 atomic settings writes",
         "worst write " + std::to_string(worst_ms) + " ms");

  // Step 2: DPAPI envelope round-trip. The test value is a public
  // constant; only the match result is printed.
  const std::string test_value = "qassimz-smoke-test-value";
  const auto envelope = qcore::security::dpapi_protect(
      {reinterpret_cast<const std::uint8_t*>(test_value.data()),
       test_value.size()});
  if (!envelope.has_value()) {
    report(false, "DPAPI protect", error_text(envelope.error()));
  } else {
    const std::filesystem::path secret_file = dir / "secret.qsec";
    const auto stored =
        qcore::storage::write_file_atomic(secret_file, envelope.value());
    if (!stored.has_value()) {
      report(false, "DPAPI envelope store", error_text(stored.error()));
    } else {
      const std::vector<std::uint8_t> loaded = read_all(secret_file);
      const auto opened = qcore::security::dpapi_unprotect(loaded);
      if (!opened.has_value()) {
        report(false, "DPAPI unprotect", error_text(opened.error()));
      } else {
        const auto plain = opened.value().bytes();
        const bool match =
            plain.size() == test_value.size() &&
            std::equal(plain.begin(), plain.end(), test_value.begin());
        report(match, "DPAPI envelope round-trip",
               match ? "plaintext matches" : "plaintext mismatch");
      }
    }
  }

  std::printf(
      "manual step (not automated): repeat the DPAPI check as a "
      "second standard user — the first user's envelope must fail "
      "closed.\n");
  std::printf("SMOKE %s (%d failure(s))\n",
              g_failures == 0 ? "PASS" : "FAIL", g_failures);
  return g_failures == 0 ? 0 : 1;
}
