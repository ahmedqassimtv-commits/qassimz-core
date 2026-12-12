// apps/qassimz-host — the headless settings-save self-test (E0.9, GAP-02).
#include "selftest.hpp"

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "qcore/storage/settings_store.hpp"

#ifdef _WIN32
#include <windows.h>

#include <shellapi.h>

#include "qcore/path_text.hpp"
#endif

namespace qassimz::host_app {
namespace {

constexpr std::string_view kFlagWithEquals = "--selftest-settings-saves=";

bool parse_positive_count(std::string_view text, int& out) {
  if (text.empty() || text.size() > 9) {
    return false;
  }
  int value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
    value = value * 10 + (c - '0');
  }
  if (value < 1 || value > kSettingsSelftestMaxSaves) {
    return false;
  }
  out = value;
  return true;
}

#ifdef _WIN32
// A GUI-subsystem binary has no console of its own; attaching to the one that
// launched it is what makes the output visible when the check is run from a
// command prompt, which is how the GAP-02 step is written.
void attach_parent_console() {
  if (AttachConsole(ATTACH_PARENT_PROCESS) == 0) {
    return;
  }
  FILE* stream = nullptr;
  if (freopen_s(&stream, "CONOUT$", "w", stdout) != 0) {
    return;
  }
  if (freopen_s(&stream, "CONOUT$", "w", stderr) != 0) {
    return;
  }
}
#endif

}  // namespace

settings_selftest_request parse_settings_selftest_flag(
    std::span<const std::string_view> args) {
  settings_selftest_request request;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view arg = args[i];
    if (arg == kSettingsSelftestFlag) {
      request.present = true;
      if (i + 1 < args.size()) {
        int count = 0;
        if (parse_positive_count(args[i + 1], count)) {
          request.saves = count;
        }
      }
      continue;
    }
    if (arg.size() > kFlagWithEquals.size() &&
        arg.substr(0, kFlagWithEquals.size()) == kFlagWithEquals) {
      request.present = true;
      int count = 0;
      if (parse_positive_count(arg.substr(kFlagWithEquals.size()), count)) {
        request.saves = count;
      }
    }
  }
  return request;
}

#ifdef _WIN32
settings_selftest_request parse_settings_selftest_flag_win32(
    const wchar_t* command_line) {
  if (command_line == nullptr) {
    return settings_selftest_request{};
  }
  int argc = 0;
  LPWSTR* argv = ::CommandLineToArgvW(command_line, &argc);
  if (argv == nullptr) {
    return settings_selftest_request{};
  }
  std::vector<std::string> owned;
  owned.reserve(argc > 0 ? static_cast<std::size_t>(argc) : 0U);
  for (int i = 1; i < argc; ++i) {
    owned.push_back(qcore::path_to_utf8(argv[i]));
  }
  ::LocalFree(argv);
  std::vector<std::string_view> views;
  views.reserve(owned.size());
  for (const std::string& token : owned) {
    views.emplace_back(token);
  }
  return parse_settings_selftest_flag(views);
}
#endif

bool run_settings_save_selftest(const std::filesystem::path& settings_path,
                                int saves) {
#ifdef _WIN32
  attach_parent_console();
#endif
  std::printf("QASSIMZ settings-save self-test\n");
  std::printf("  file : %s\n", settings_path.string().c_str());
  std::printf("  saves: %d\n\n", saves);

  qcore::result<qcore::storage::settings_store> loaded =
      qcore::storage::settings_store::load(settings_path);
  if (!loaded.has_value()) {
    std::printf("FAIL: could not open the settings file: %s\n",
                loaded.error().to_string().c_str());
    return false;
  }
  qcore::storage::settings_store store = std::move(loaded).take_value();

  int failures = 0;
  for (int i = 1; i <= saves; ++i) {
    const auto started = std::chrono::steady_clock::now();
    // A refused write is a failed round: the point of the loop is that the
    // store accepts the new value and replaces the file, not that the call
    // was made.
    const qcore::result<void> written =
        store.set_integer("selftest.save_index", i);
    if (!written.has_value()) {
      ++failures;
      std::printf("save %d/%d: FAIL (0 ms) set refused: %s\n", i, saves,
                  written.error().to_string().c_str());
      continue;
    }
    const qcore::result<void> saved = store.save();
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started)
            .count();
    if (saved.has_value()) {
      std::printf("save %d/%d: PASS (%lld ms)\n", i, saves,
                  static_cast<long long>(elapsed_ms));
      continue;
    }
    ++failures;
    std::printf("save %d/%d: FAIL (%lld ms) %s\n", i, saves,
                static_cast<long long>(elapsed_ms),
                saved.error().to_string().c_str());
  }

  std::printf("\n");
  if (failures == 0) {
    std::printf("RESULT: PASS - %d/%d saves succeeded\n", saves, saves);
    return true;
  }
  std::printf("RESULT: FAIL - %d of %d saves failed\n", failures, saves);
  return false;
}

}  // namespace qassimz::host_app
