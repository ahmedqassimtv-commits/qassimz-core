// qcore::diagnostics — crash capture + reporting (Phase 2).
//
// Windows backend: custom in-process WER-style handler
// (SetUnhandledExceptionFilter + MiniDumpWriteDump + DbgHelp symbol
// resolution). The backend sits behind the crash_backend interface so a
// Crashpad/Sentry backend can replace it later without touching callers.
// No sentry-native / crashpad dependency (owner decision, Phase 2).
//
// Non-Windows: install() returns kUnsupported ("crash capture is
// Windows-only in Phase 02"); capture_stack_trace() uses backtrace() on
// Linux and returns an empty vector elsewhere. write_crash_report() works
// on all platforms (pure file writing).
//
// Implementation note: the WER backend's process-wide state (options,
// previous filter, installed flag) lives in diagnostics.cpp, not in the
// class — that keeps Windows types out of this public header. The class
// remains the install/uninstall facade; installing while any backend
// instance is active returns an error.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/logging.hpp"
#include "qcore/memory_monitor.hpp"
#include "qcore/result.hpp"

namespace qcore::diagnostics {

struct stack_frame {
  std::string address;   // hex string, e.g. "0x00007FF612345678"
  std::string function;  // undecorated symbol name, empty when unresolved
  std::string file;      // source file, empty when unknown
  std::uint32_t line = 0;
};

struct crash_report {
  std::string version;
  std::string git_commit;
  std::string build_type;
  std::string compiler;
  std::string exception_code_hex;  // hex, e.g. "0xC0000005" (named _hex:
  // MSVC's excpt.h, pulled in by windows.h, defines `exception_code` as a
  // macro for `_exception_code` — the plain name can never be a member in
  // a TU that includes windows.h; run #8 failed with C2039 on it)
  std::string exception_address;  // hex
  std::string module_base;        // hex, base of the crashing module (needed
                                  // to compute RVAs for offline symbolization)
  std::vector<stack_frame> stack_trace;
  std::vector<qcore::logging::record> breadcrumbs;
  qcore::memory_snapshot memory;
  std::string timestamp;  // ISO 8601 UTC
};

struct crash_handler_options {
  std::filesystem::path dump_directory;  // required, must exist or be creatable
  std::string dump_prefix = "qcore-crash";
};

class crash_backend {
 public:
  crash_backend() = default;
  crash_backend(const crash_backend&) = delete;
  crash_backend& operator=(const crash_backend&) = delete;
  crash_backend(crash_backend&&) = delete;
  crash_backend& operator=(crash_backend&&) = delete;
  virtual ~crash_backend() = default;

  virtual qcore::result<void> install(const crash_handler_options& options) = 0;
  virtual void uninstall() = 0;
  virtual std::string_view name() const = 0;
};

class wer_crash_backend : public crash_backend {
 public:
  wer_crash_backend() = default;
  wer_crash_backend(const wer_crash_backend&) = delete;
  wer_crash_backend& operator=(const wer_crash_backend&) = delete;
  wer_crash_backend(wer_crash_backend&&) = delete;
  wer_crash_backend& operator=(wer_crash_backend&&) = delete;
  ~wer_crash_backend() override;

  qcore::result<void> install(const crash_handler_options& options) override;
  void uninstall() override;
  std::string_view name() const override { return "wer-minidump"; }

 private:
  // Non-virtual shutdown logic: the destructor must not call the virtual
  // uninstall() (clang-analyzer-optin.cplusplus.VirtualCall), so both the
  // destructor and uninstall() call this instead.
  void uninstall_impl();
};

// Free functions (the public API; uses the WER backend).
qcore::result<void> install_crash_handler(const crash_handler_options& options);
void uninstall_crash_handler();

// Captures the CURRENT thread's stack (no crash needed) — used by tests
// and by the crash handler. On Windows the symbols are resolved via
// CaptureStackBackTrace + SymFromAddr/SymGetLineFromAddr (SymInitialize is
// pointed at the executable's directory so the matching PDB is used).
// On Linux the function names may be mangled (backtrace_symbols).
std::vector<stack_frame> capture_stack_trace(std::size_t max_frames = 64);

// Writes a crash_report as JSON (hand-rolled writer with correct string
// escaping; no JSON dependency). Works on all platforms.
qcore::result<void> write_crash_report(const std::filesystem::path& path,
                                       const crash_report& report);

namespace test {

// Deliberately crashes the process with a null-pointer write (access
// violation 0xC0000005). Used only by the qcore-crash-test harness; never
// call from unit tests.
void deliberate_null_crash();

}  // namespace test

}  // namespace qcore::diagnostics
