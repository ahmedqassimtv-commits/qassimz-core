// Windows subprocess crash-dump secret-leak canary probe
// (Phase 05 PR 2, Instinct amendment 4).
//
// Installs the real crash handler, constructs a 31-byte canary secret strictly
// on the heap inside secret_buffer (never stored in .rdata or on the stack),
// exercises sha256 + DPAPI protect/unprotect, logs breadcrumbs, and triggers a
// deliberate crash WHILE both secret_buffer instances are still alive.
// verify_secret_leak_dump.cmake then scans BOTH the real .dmp binary (HEX) and
// the .json report and fails if any canary byte sequence appears.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <utility>
#include <vector>

#include "qcore/diagnostics.hpp"
#include "qcore/logging.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace {

// XOR-0x5A encoded 31-byte canary (plaintext never resides in .rdata).
constexpr std::array<std::uint8_t, 31> kEncodedCanary = {
    0x0BU, 0x1BU, 0x09U, 0x09U, 0x13U, 0x17U, 0x00U, 0x77U,
    0x19U, 0x1BU, 0x14U, 0x1BU, 0x08U, 0x03U, 0x77U, 0x63U,
    0x1CU, 0x6EU, 0x1BU, 0x6DU, 0x19U, 0x68U, 0x1FU, 0x6BU,
    0x18U, 0x62U, 0x1EU, 0x6CU, 0x6AU, 0x69U, 0x6FU,
};

qcore::result<qcore::security::secret_buffer> make_heap_canary() {
  std::vector<std::uint8_t> decoded(kEncodedCanary.size());
  for (std::size_t i = 0; i < kEncodedCanary.size(); ++i) {
    decoded[i] = static_cast<std::uint8_t>(kEncodedCanary[i] ^ 0x5AU);
  }
  auto buf = qcore::security::secret_buffer::from_bytes(decoded);
  qcore::security::secure_zero(decoded.data(), decoded.size());
  return buf;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  try {
    if (argc < 2 || argv[1] == nullptr) {
      std::fputs("usage: qcore-security-secret-canary <dump-dir>\n", stderr);
      return 1;
    }

    ::SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);

    const qcore::result<void> hardened = qcore::security::harden_dll_loading(
        qcore::security::dll_search_scope::system32_only);
    if (!hardened.has_value()) {
      std::fprintf(stderr, "canary-probe: harden_dll_loading failed: %s\n",
                   hardened.error().to_string().c_str());
      return 2;
    }

    qcore::diagnostics::crash_handler_options opts;
    opts.dump_directory = std::filesystem::path(argv[1]);
    const qcore::result<void> installed =
        qcore::diagnostics::install_crash_handler(opts);
    if (!installed.has_value()) {
      std::fprintf(stderr, "canary-probe: install_crash_handler failed: %s\n",
                   installed.error().to_string().c_str());
      return 3;
    }

    auto canary_res = make_heap_canary();
    if (!canary_res.has_value()) {
      std::fputs("canary-probe: make_heap_canary failed\n", stderr);
      return 4;
    }
    const qcore::security::secret_buffer live_secret =
        std::move(canary_res).take_value();

    // Exercise SHA-256 and DPAPI protect/unprotect so OS buffers and scratch
    // paths are also proven free of stack/dump leakage.
    const auto digest = qcore::security::sha256(live_secret.bytes());
    if (!digest.has_value()) {
      std::fputs("canary-probe: sha256 failed\n", stderr);
      return 5;
    }
    const auto envelope = qcore::security::dpapi_protect(live_secret.bytes());
    if (!envelope.has_value()) {
      std::fputs("canary-probe: dpapi_protect failed\n", stderr);
      return 6;
    }
    auto round_trip_res = qcore::security::dpapi_unprotect(envelope.value());
    if (!round_trip_res.has_value()) {
      std::fputs("canary-probe: dpapi_unprotect failed\n", stderr);
      return 7;
    }
    const qcore::security::secret_buffer round_trip_secret =
        std::move(round_trip_res).take_value();

    qcore::logging::logger::instance().info(
        "secret-canary-armed", "qcore.security.canary");
    static_cast<void>(qcore::logging::logger::instance().flush());

    // Crash deliberately while live_secret and round_trip_secret are still
    // alive on the heap (worst-case crash before destructors run).
    if (live_secret.size() == round_trip_secret.size()) {
      qcore::diagnostics::test::deliberate_null_crash();
    }

    std::fputs("canary-probe: deliberate crash did not terminate\n", stderr);
    return 8;
  } catch (const std::exception& e) {
    std::fputs(e.what(), stderr);
    std::fputc('\n', stderr);
    return 9;
  } catch (...) {
    std::fputs("canary-probe: unknown exception\n", stderr);
    return 10;
  }
}
