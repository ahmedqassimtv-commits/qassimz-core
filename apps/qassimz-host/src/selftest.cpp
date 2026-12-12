// apps/qassimz-host — the headless settings-save self-test (E0.9, GAP-02).
#include "selftest.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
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
  // LocalFree takes an HLOCAL; the cast is explicit because LPWSTR* to
  // void* is a multi-level pointer conversion that C++ will not make quietly
  // on the reader's behalf.
  ::LocalFree(static_cast<void*>(argv));
  std::vector<std::string_view> views;
  views.reserve(owned.size());
  for (const std::string& token : owned) {
    views.emplace_back(token);
  }
  return parse_settings_selftest_flag(views);
}
#endif

namespace {

// A directory under the system temporary path, created on demand and removed
// when this object goes out of scope, so no exit path leaves settings files
// behind.
class scratch_directory {
 public:
  scratch_directory() = default;
  ~scratch_directory() {
    // A destructor that throws during unwinding terminates the process, and
    // this one deletes a directory, so the removal cannot be allowed to
    // propagate. The explicit remove() the caller makes before printing its
    // result is where a failure is reported; anything left here is swallowed.
    try {
      (void)remove();
    } catch (...) {
      // Deliberately swallowed: a destructor has nobody to report to.
    }
  }

  scratch_directory(const scratch_directory&) = delete;
  scratch_directory& operator=(const scratch_directory&) = delete;
  scratch_directory(scratch_directory&&) = delete;
  scratch_directory& operator=(scratch_directory&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

  [[nodiscard]] bool create() {
    std::error_code error;
    const std::filesystem::path base =
        std::filesystem::temp_directory_path(error);
    if (error) {
      return false;
    }
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 8; ++attempt) {
      const std::filesystem::path candidate =
          base / ("qassimz-selftest-" + std::to_string(stamp) + "-" +
                  std::to_string(attempt));
      std::error_code created_error;
      if (std::filesystem::create_directory(candidate, created_error)) {
        path_ = candidate;
        return true;
      }
      if (created_error) {
        return false;
      }
    }
    return false;
  }

  [[nodiscard]] bool remove() {
    if (path_.empty()) {
      return true;
    }
    // The error_code overload does not throw, but the path operations around
    // it can allocate, so the whole removal is guarded: the answer is a
    // bool, never an exception.
    try {
      std::error_code error;
      std::filesystem::remove_all(path_, error);
      if (error) {
        return false;
      }
      path_.clear();
      return true;
    } catch (...) {
      return false;
    }
  }

 private:
  std::filesystem::path path_;
};

}  // namespace

bool run_settings_save_selftest(const std::filesystem::path& log_directory,
                                int saves) {
#ifdef _WIN32
  attach_parent_console();
#endif
  // The transcript goes to a file as well as the console. A WIN32-subsystem
  // exe launched from Explorer has no console to write to, and cmd does not
  // wait for one, so a printed result alone can vanish before anyone reads
  // it. The log is the evidence the manual check is meant to produce.
  const std::filesystem::path log_path =
      log_directory / "settings-selftest.log";
  std::ofstream log(log_path, std::ios::out | std::ios::trunc);

  const auto emit = [&log](const std::string& line) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    if (log.is_open()) {
      log << line << '\n';
      log.flush();
    }
  };

  emit("QASSIMZ settings-save self-test");
  emit("  log  : " + log_path.string());
  emit("  saves: " + std::to_string(saves));

  // Every save happens in a directory this run creates and deletes. The
  // settings file the application actually uses is never opened: a
  // diagnostic that can damage the configuration it is meant to protect is
  // worse than the gap it closes.
  scratch_directory scratch;
  if (!scratch.create()) {
    emit("");
    emit("RESULT: FAIL - could not create a temporary directory");
    return false;
  }
  const std::filesystem::path settings_path = scratch.path() / "settings.json";
  emit("  file : " + settings_path.string() + " (temporary, removed at the end)");
  emit("");

  qcore::result<qcore::storage::settings_store> loaded =
      qcore::storage::settings_store::load(settings_path);
  if (!loaded.has_value()) {
    emit("RESULT: FAIL - could not open the temporary settings file: " +
         loaded.error().to_string());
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
      emit("save " + std::to_string(i) + "/" + std::to_string(saves) +
           ": FAIL (0 ms) the store refused the value: " +
           written.error().to_string());
      continue;
    }
    const qcore::result<void> saved = store.save();
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started)
            .count();
    const std::string head = "save " + std::to_string(i) + "/" +
                             std::to_string(saves) + ": ";
    if (saved.has_value()) {
      emit(head + "PASS (" + std::to_string(elapsed_ms) + " ms)");
      continue;
    }
    ++failures;
    emit(head + "FAIL (" + std::to_string(elapsed_ms) +
         " ms) " + saved.error().to_string());
  }

  emit("");
  const bool removed = scratch.remove();
  if (!removed) {
    emit("note: the temporary directory could not be removed: " +
         scratch.path().string());
  }
  if (failures == 0) {
    emit("RESULT: PASS - " + std::to_string(saves) + "/" +
         std::to_string(saves) + " saves succeeded");
    return true;
  }
  emit("RESULT: FAIL - " + std::to_string(failures) + " of " +
       std::to_string(saves) + " saves failed");
  return false;
}

}  // namespace qassimz::host_app
