// qcore-crash-test — deliberate-crash harness (Phase 2).
//
// Runs the WER crash backend end to end: installs the handler, logs three
// breadcrumbs, then crashes with a null-pointer write. The dedicated CI job
// runs this executable and verifies the dump + JSON report with
// verify_crash.ps1. Never returns on Windows (the crash terminates the
// process). On non-Windows, install fails with kUnsupported and the harness
// exits 0 without crashing.
//
// Exit-code contract (Windows): the process terminates with the unhandled
// exception code 0xC0000005 (PowerShell $LASTEXITCODE = -1073741819). The CI
// job must expect exactly that code — it is the proof the crash happened.
#include <cstdio>
#include <iostream>
#include <string>

#include "qcore/diagnostics.hpp"
#include "qcore/error.hpp"
#include "qcore/logging.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

int main(int argc, char** argv) {
  try {
    std::string dump_dir = ".";
    if (argc >= 2) {
      dump_dir = argv[1];
    }

#if defined(_WIN32)
    // Suppress the WER fault dialog FIRST so CI can never hang on it.
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
#endif

    qcore::diagnostics::crash_handler_options options;
    options.dump_directory = dump_dir;
    const qcore::result<void> installed =
        qcore::diagnostics::install_crash_handler(options);
    if (!installed.has_value()) {
      // Unsupported (non-Windows) is the only acceptable failure here: exit 0
      // means "nothing to capture on this platform". Any other failure (bad
      // dump directory, already installed, ...) is a real error and must NOT
      // masquerade as a pass.
      if (installed.error().code == qcore::errors::kUnsupported) {
        std::cout << "crash capture unsupported on this platform" << '\n';
        return 0;
      }
      std::cout << "crash-test: failed to install crash handler: "
                << installed.error().to_string() << '\n';
      return 1;
    }

    // The global logger is used with its defaults: console sink only and the
    // default breadcrumb ring capacity. No file sink is configured here.
    qcore::logging::logger::instance().info("crash-test-start", "crash-test");
    qcore::logging::logger::instance().info("crash-test-armed", "crash-test");
    qcore::logging::logger::instance().info("crash-test-crashing", "crash-test");
    // Flush result is explicitly discarded: breadcrumbs already sit in the
    // ring buffer (the crash report reads them from there), and a drain
    // timeout must not stop the crash itself.
    static_cast<void>(qcore::logging::logger::instance().flush());
    // Flush the stream itself so the three breadcrumbs leave the buffer
    // before the deliberate crash (0xC0000005) terminates the process.
    std::cout.flush();

    qcore::diagnostics::test::deliberate_null_crash();

    // Unreachable on Windows: the null-pointer write terminates the process
    // inside the crash handler. Reached only if the crash somehow returns.
    std::cout << "crash-test: deliberate crash did not terminate the process"
              << '\n';
    return 1;
  } catch (const std::exception& e) {
    std::fputs(e.what(), stderr);
    std::fputc('\n', stderr);
    return 1;
  } catch (...) {
    std::fputs("unknown exception\n", stderr);
    return 1;
  }
}
