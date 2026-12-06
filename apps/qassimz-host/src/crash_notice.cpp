#include "crash_notice.hpp"

#include <chrono>
#include <fstream>
#include <system_error>

#include "qcore/error.hpp"

namespace qassimz::host_app {
namespace {

constexpr std::uint32_t kMaxCountedReports = 200;
constexpr const char* kCategory = "qassimz.host.crash_notice";

// A report file is <prefix>-<...><dump suffix>. The report
// sibling and every unrelated name are ignored, so each crash
// is counted once, by its dump.
bool is_report_file(const std::filesystem::path& path) {
  const std::string name = path.filename().string();
  const std::string prefix = dump_prefix() + "-";
  if (!name.starts_with(prefix)) {
    return false;
  }
  return name.ends_with(kDumpSuffix);
}

}  // namespace

std::string language_from_primary(std::uint16_t primary_language) {
  return primary_language == kPrimaryLanguageArabic ? "ar" : "en";
}

qcore::result<crash_notice_state> read_crash_notice(
    const std::filesystem::path& dump_directory,  // NOLINT(bugprone-easily-swappable-parameters) -- signature fixed by the Shell crash-dialog order; call sites name both roots
    const std::filesystem::path& app_data_root,
    std::uint16_t primary_language) {
  crash_notice_state state;
  state.language = language_from_primary(primary_language);

  std::error_code ec;
  if (!std::filesystem::is_directory(dump_directory, ec)) {
    // No dump directory yet means no crash was ever recorded —
    // a normal first run, not an error.
    return qcore::result<crash_notice_state>::ok(state);
  }

  const std::filesystem::path marker = app_data_root / kMarkerFileName;
  const bool marker_present = std::filesystem::exists(marker, ec);
  std::filesystem::file_time_type marker_time{};
  if (marker_present) {
    marker_time = std::filesystem::last_write_time(marker, ec);
    if (ec) {
      return qcore::result<crash_notice_state>::err(qcore::make_error(
          qcore::errors::kInternal,
          "could not stat the crash-notice marker: " + ec.message(),
          kCategory));
    }
  }

  std::uint32_t unacknowledged = 0;
  for (const auto& entry :
       std::filesystem::directory_iterator(dump_directory, ec)) {
    if (unacknowledged >= kMaxCountedReports) {
      break;
    }
    if (!entry.is_regular_file(ec) || !is_report_file(entry.path())) {
      continue;
    }
    if (!marker_present) {
      ++unacknowledged;
      continue;
    }
    const auto written = entry.last_write_time(ec);
    if (ec) {
      continue;
    }
    if (written > marker_time) {
      ++unacknowledged;
    }
  }
  if (ec) {
    return qcore::result<crash_notice_state>::err(qcore::make_error(
        qcore::errors::kInternal,
        "could not scan the dump directory: " + ec.message(),
        kCategory));
  }

  state.unacknowledged = unacknowledged;
  state.present = unacknowledged > 0;
  return qcore::result<crash_notice_state>::ok(state);
}

qcore::result<void> acknowledge_crash_notice(
    const std::filesystem::path& app_data_root) {
  const std::filesystem::path marker = app_data_root / kMarkerFileName;
  std::error_code ec;
  if (!std::filesystem::exists(marker, ec)) {
    std::ofstream create(marker, std::ios::binary | std::ios::app);
    if (!create) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kInternal,
          "could not create the crash-notice marker", kCategory));
    }
  }
  std::filesystem::last_write_time(
      marker, std::filesystem::file_time_type::clock::now(), ec);
  if (ec) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInternal,
        "could not touch the crash-notice marker: " + ec.message(),
        kCategory));
  }
  return qcore::result<void>::ok();
}

}  // namespace qassimz::host_app
