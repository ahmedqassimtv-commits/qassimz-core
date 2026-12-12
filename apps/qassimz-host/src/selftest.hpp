// apps/qassimz-host — the headless settings-save self-test (E0.9, GAP-02).
//
// GAP-02 asks a person to "perform 20 settings saves in a row" on a real
// machine with Defender real-time protection on, to prove that atomic_file's
// replace retry survives a real on-access lock on MoveFileExW. Until this
// existed nothing in the host could perform a settings save, so the check
// could not be carried out at all.
//
// This is a command-line path on the existing binary, not a UI and not a
// bridge type: `qassimz-host.exe --selftest-settings-saves [N]` performs N
// saves through the real settings_store::save() -> atomic_file replace path
// and prints one PASS/FAIL line per save. It runs only when the flag is
// present, opens no window and creates no host.
//
// It writes to a throwaway directory it creates and deletes, never to the
// real settings file. A diagnostic that can damage the configuration it is
// meant to protect is worse than the gap it closes. Only the transcript log
// survives, beside the app's own data, and it is a log and nothing else.
#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <string_view>

namespace qassimz::host_app {

// The flag, spelled once.
inline constexpr std::string_view kSettingsSelftestFlag =
    "--selftest-settings-saves";

// Twenty saves is what GAP-02 asks for; the bound keeps a typo from running
// for an hour.
inline constexpr int kSettingsSelftestDefaultSaves = 20;
inline constexpr int kSettingsSelftestMaxSaves = 1000;

struct settings_selftest_request {
  bool present = false;
  int saves = kSettingsSelftestDefaultSaves;
};

// Portable parser over argument tokens (excluding argv[0]). Accepts
// `--selftest-settings-saves`, `--selftest-settings-saves N` and
// `--selftest-settings-saves=N`. A count that is not a positive integer, or
// is above the bound, leaves the default in place rather than failing: the
// self-test's job is to run, not to validate arguments.
[[nodiscard]] settings_selftest_request parse_settings_selftest_flag(
    std::span<const std::string_view> args);

#ifdef _WIN32
// Parses wWinMain's command_line parameter (which excludes the executable
// name), the same way the launch-argument helpers do.
[[nodiscard]] settings_selftest_request parse_settings_selftest_flag_win32(
    const wchar_t* command_line);
#endif

// Performs `saves` settings writes, each one a real atomic replace, inside a
// temporary directory this function creates and removes, and prints one line
// per save plus a summary. Returns true when every save succeeded.
//
// `log_directory` receives `settings-selftest.log`, the transcript that is the
// evidence the manual check produces; nothing else is written there. The
// settings file the application actually uses is never opened, read or
// written, so running this cannot change or lose the owner's configuration.
[[nodiscard]] bool run_settings_save_selftest(
    const std::filesystem::path& log_directory, int saves);

}  // namespace qassimz::host_app
