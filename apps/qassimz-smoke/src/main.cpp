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
//
// Second-user DPAPI check (step 4 of the smoke plan): the default
// run protects and unprotects as the same user, which cannot prove
// cross-user isolation. Two extra modes do:
//   qassimz-smoke --protect-file <path>
//       Protects the test value and writes the envelope to <path>
//       (run as user A; use a path user B can read, e.g. under
//       C:\Users\Public\).
//   qassimz-smoke --unprotect-file <path>
//       Tries to unprotect the envelope at <path> (run as user B).
//       Exit 3 + "BLOCKED" is the CORRECT result for another
//       user's envelope; exit 0 means the plaintext was recovered
//       (correct only for the user who created the envelope).
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/path_text.hpp"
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

const std::string& test_value() {
  static const std::string value = "qassimz-smoke-test-value";
  return value;
}

std::string current_user_name() {
  wchar_t buffer[256]{};
  DWORD size = static_cast<DWORD>(std::size(buffer));
  if (GetUserNameW(buffer, &size) == FALSE) {
    return "unknown";
  }
  return qcore::path_to_utf8(std::filesystem::path(buffer));
}

// --protect-file <path>: writes a DPAPI envelope of the test value
// to <path> so another user can attempt to unprotect it.
int protect_file_mode(const std::filesystem::path& path) {
  std::printf("qassimz-smoke — protect-file mode (user: %s)\n",
              current_user_name().c_str());
  const auto envelope = qcore::security::dpapi_protect(
      {reinterpret_cast<const std::uint8_t*>(test_value().data()),
       test_value().size()});
  if (!envelope.has_value()) {
    std::printf("[FAIL] DPAPI protect — %s\n",
                error_text(envelope.error()).c_str());
    return 1;
  }
  const auto stored =
      qcore::storage::write_file_atomic(path, envelope.value());
  if (!stored.has_value()) {
    std::printf("[FAIL] envelope write — %s\n",
                error_text(stored.error()).c_str());
    return 1;
  }
  const std::string path_utf8 = qcore::path_to_utf8(path);
  std::printf("[PASS] envelope written: %s (%zu bytes)\n",
              path_utf8.c_str(), envelope.value().size());
  std::printf(
      "next: sign in as the second standard user and run\n"
      "  qassimz-smoke --unprotect-file \"%s\"\n",
      path_utf8.c_str());
  return 0;
}

// --unprotect-file <path>: attempts to unprotect an envelope file.
// Exit codes: 0 = plaintext recovered and matches (expected only
// for the user who created the envelope), 3 = DPAPI refused
// (BLOCKED — the correct result for another user's envelope),
// 1 = the check itself could not run.
int unprotect_file_mode(const std::filesystem::path& path) {
  std::printf("qassimz-smoke — unprotect-file mode (user: %s)\n",
              current_user_name().c_str());
  const std::vector<std::uint8_t> loaded = read_all(path);
  if (loaded.empty()) {
    std::printf("[FAIL] cannot read envelope file: %s\n",
                qcore::path_to_utf8(path).c_str());
    return 1;
  }
  const auto opened = qcore::security::dpapi_unprotect(loaded);
  if (!opened.has_value()) {
    std::printf("BLOCKED: DPAPI refused to unprotect this envelope "
                "(%s)\n",
                error_text(opened.error()).c_str());
    std::printf(
        "this is the CORRECT result when the envelope belongs to a "
        "different user (fail-closed).\n");
    return 3;
  }
  const auto plain = opened.value().bytes();
  const bool match = plain.size() == test_value().size() &&
                     std::equal(plain.begin(), plain.end(),
                                test_value().begin());
  std::printf("UNPROTECTED OK: plaintext %s\n",
              match ? "matches" : "does NOT match");
  std::printf(
      "correct only if this is the same user who created the "
      "envelope; for a different user this is a FAILURE.\n");
  return match ? 0 : 1;
}

int run_smoke(int argc, wchar_t** argv) {
  if (argc == 3 && std::wstring(argv[1]) == L"--protect-file") {
    return protect_file_mode(std::filesystem::path(argv[2]));
  }
  if (argc == 3 && std::wstring(argv[1]) == L"--unprotect-file") {
    return unprotect_file_mode(std::filesystem::path(argv[2]));
  }
  if (argc != 1) {
    std::printf(
        "usage:\n"
        "  qassimz-smoke                          full smoke\n"
        "  qassimz-smoke --protect-file <path>    write envelope\n"
        "  qassimz-smoke --unprotect-file <path>  try to open it\n");
    return 1;
  }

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
  std::printf("work dir: %s\n", qcore::path_to_utf8(dir).c_str());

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
  const auto envelope = qcore::security::dpapi_protect(
      {reinterpret_cast<const std::uint8_t*>(test_value().data()),
       test_value().size()});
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
            plain.size() == test_value().size() &&
            std::equal(plain.begin(), plain.end(), test_value().begin());
        report(match, "DPAPI envelope round-trip",
               match ? "plaintext matches" : "plaintext mismatch");
      }
    }
  }

  std::printf(
      "manual step (second-user DPAPI check): run\n"
      "  qassimz-smoke --protect-file C:\\Users\\Public\\envelope.qsec\n"
      "as this user, then as a second standard user run\n"
      "  qassimz-smoke --unprotect-file "
      "C:\\Users\\Public\\envelope.qsec\n"
      "and confirm it prints BLOCKED.\n");
  std::printf("SMOKE %s (%d failure(s))\n",
              g_failures == 0 ? "PASS" : "FAIL", g_failures);
  return g_failures == 0 ? 0 : 1;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  static_cast<void>(::SetConsoleOutputCP(CP_UTF8));
  try {
    return run_smoke(argc, argv);
  } catch (const std::exception& ex) {
    std::printf("[FAIL] unhandled exception — %s\n", ex.what());
    return 1;
  } catch (...) {
    std::printf("[FAIL] unhandled unknown exception\n");
    return 1;
  }
}
