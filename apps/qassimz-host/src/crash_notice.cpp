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

  std::error_code dir_ec;
  if (!std::filesystem::is_directory(dump_directory, dir_ec)) {
    // No dump directory yet means no crash was ever recorded —
    // a normal first run, not an error.
    // Note: an unreadable dump directory currently reads the same as "no crash".
    return qcore::result<crash_notice_state>::ok(state);
  }

  const std::filesystem::path marker = app_data_root / kMarkerFileName;
  std::error_code marker_ec;
  const bool marker_present = std::filesystem::exists(marker, marker_ec);
  std::filesystem::file_time_type marker_time{};
  if (marker_present) {
    marker_time = std::filesystem::last_write_time(marker, marker_ec);
    if (marker_ec) {
      return qcore::result<crash_notice_state>::err(qcore::make_error(
          qcore::errors::kInternal,
          "could not stat the crash-notice marker: " + marker_ec.message(),
          kCategory));
    }
  }

  std::uint32_t unacknowledged = 0;
  std::error_code iter_ec;
  std::filesystem::directory_iterator it(dump_directory, iter_ec);
  if (iter_ec) {
    return qcore::result<crash_notice_state>::err(qcore::make_error(
        qcore::errors::kInternal,
        "could not scan the dump directory: " + iter_ec.message(),
        kCategory));
  }
  const std::filesystem::directory_iterator end;
  for (; it != end; it.increment(iter_ec)) {
    if (iter_ec) {
      return qcore::result<crash_notice_state>::err(qcore::make_error(
          qcore::errors::kInternal,
          "could not scan the dump directory: " + iter_ec.message(),
          kCategory));
    }
    if (unacknowledged >= kMaxCountedReports) {
      break;
    }
    const auto& entry = *it;
    std::error_code entry_ec;
    if (!entry.is_regular_file(entry_ec) || entry_ec ||
        !is_report_file(entry.path())) {
      continue;
    }
    if (!marker_present) {
      ++unacknowledged;
      continue;
    }
    const auto written = entry.last_write_time(entry_ec);
    if (entry_ec) {
      continue;
    }
    if (written > marker_time) {
      ++unacknowledged;
    }
  }
  if (iter_ec) {
    return qcore::result<crash_notice_state>::err(qcore::make_error(
        qcore::errors::kInternal,
        "could not scan the dump directory: " + iter_ec.message(),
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
