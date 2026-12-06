// Crash-recovery notice state (Shell crash dialog): decides, at
// startup, whether an unacknowledged crash report exists in the
// dump directory the host already resolved and secured. Portable
// C++20 (filesystem + chrono only, no Win32 in the logic) so the
// same code is unit-tested on the Linux CI job.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "qcore/diagnostics.hpp"
#include "qcore/result.hpp"

namespace qassimz::host_app {

// PRIMARYLANGID value for Arabic (windows.h LANG_ARABIC); defined
// here so the logic stays portable and testable off Windows.
inline constexpr std::uint16_t kPrimaryLanguageArabic = 0x01;

struct crash_notice_state {
  bool present = false;
  std::uint32_t unacknowledged = 0;  // capped at 200
  std::string language;              // "ar" or "en"
};

// The dump naming comes from qcore-diagnostics, not from literals
// here: dump_prefix() returns the diagnostics default prefix,
// and the suffixes name the dump/report pair the handler writes.
// Defined once in this header; crash_notice.cpp repeats none of
// them. A function, not a namespace-scope string: constructing
// the options struct at static-init time could throw where
// nobody can catch it.
inline const std::string& dump_prefix() {
  static const std::string prefix =
      qcore::diagnostics::crash_handler_options{}.dump_prefix;
  return prefix;
}
inline constexpr std::string_view kDumpSuffix = ".dmp";
inline constexpr std::string_view kReportSuffix = ".json";
inline constexpr std::string_view kMarkerFileName = "crash-notice.ack";

// Scans dump_directory for crash report files
// (kDumpPrefix + "-" ... kDumpSuffix) and compares the newest
// against the acknowledgement marker app_data_root /
// kMarkerFileName. A missing dump directory is present=false
// with no error; a missing marker means every report is
// unacknowledged. The two path parameters are adjacent by
// design (the order fixes this signature); the names are the
// contract at every call site. A report whose last-write time
// falls in the same filesystem timestamp tick as the marker
// counts as acknowledged in v1 — the comparison is strictly
// newer-than, not newer-or-equal.
qcore::result<crash_notice_state> read_crash_notice(
    const std::filesystem::path& dump_directory,
    const std::filesystem::path& app_data_root,
    std::uint16_t primary_language);

// Touches the marker in app_data_root so every report currently
// in the dump directory counts as seen. The marker never lives
// in the dump directory.
qcore::result<void> acknowledge_crash_notice(
    const std::filesystem::path& app_data_root);

std::string language_from_primary(std::uint16_t primary_language);

}  // namespace qassimz::host_app
