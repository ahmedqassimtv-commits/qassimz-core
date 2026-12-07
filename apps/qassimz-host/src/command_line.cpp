// apps/qassimz-host — command-line parsing implementation (ORDER 54, Stage 1C).
#include "command_line.hpp"

#include <string>
#include <vector>

#include "protocol_url.hpp"
#include "qcore/error.hpp"
#include "qcore/host/activation.hpp"
#include "qcore/path_text.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace qassimz::host_app {
namespace {

qcore::error bad_cli_path(std::string message) {
  return qcore::make_error(qcore::host::kActivationBadPath, std::move(message),
                           "qassimz.host.cli");
}

bool is_ascii_letter(char ch) noexcept {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

bool is_path_sep(char ch) noexcept { return ch == '\\' || ch == '/'; }

bool is_device_path(std::string_view path) noexcept {
  if (path.size() >= 4 && is_path_sep(path[0]) && is_path_sep(path[1]) &&
      (path[2] == '?' || path[2] == '.') && is_path_sep(path[3])) {
    return true;
  }
  if (path.size() >= 4 && is_path_sep(path[0]) && path[1] == '?' &&
      path[2] == '?' && is_path_sep(path[3])) {
    return true;
  }
  return false;
}

bool is_unc_path(std::string_view path) noexcept {
  return path.size() >= 2 && is_path_sep(path[0]) && is_path_sep(path[1]);
}

bool is_local_drive_absolute(std::string_view path) noexcept {
  return path.size() >= 3 && is_ascii_letter(path[0]) && path[1] == ':' &&
         is_path_sep(path[2]);
}

qcore::result<std::optional<std::string>> validate_candidate_path(
    std::string_view candidate) {
  if (candidate.empty()) {
    return qcore::result<std::optional<std::string>>::err(
        bad_cli_path("command-line document path must not be empty"));
  }
  if (candidate.size() > kMaxCommandLinePathChars) {
    return qcore::result<std::optional<std::string>>::err(
        bad_cli_path("command-line document path exceeds 4096 characters"));
  }
  for (const char ch : candidate) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20U || byte == 0x7FU) {
      return qcore::result<std::optional<std::string>>::err(bad_cli_path(
          "command-line document path contains a control character"));
    }
  }
  if (is_device_path(candidate)) {
    return qcore::result<std::optional<std::string>>::err(
        bad_cli_path("command-line device paths are not allowed"));
  }
  if (is_unc_path(candidate)) {
    return qcore::result<std::optional<std::string>>::err(
        bad_cli_path("command-line UNC paths are not allowed"));
  }
  if (!is_local_drive_absolute(candidate)) {
    return qcore::result<std::optional<std::string>>::err(
        bad_cli_path("command-line document path must be an absolute local "
                     "drive path"));
  }
  return qcore::result<std::optional<std::string>>::ok(std::string(candidate));
}

#ifdef _WIN32
struct local_free_argv {
  LPWSTR* ptr = nullptr;
  local_free_argv() = default;
  explicit local_free_argv(LPWSTR* raw) noexcept : ptr(raw) {}
  ~local_free_argv() noexcept {
    if (ptr != nullptr) {
      ::LocalFree(static_cast<void*>(ptr));
    }
  }
  local_free_argv(const local_free_argv&) = delete;
  local_free_argv& operator=(const local_free_argv&) = delete;
  local_free_argv(local_free_argv&&) = delete;
  local_free_argv& operator=(local_free_argv&&) = delete;
};

bool is_all_whitespace(const wchar_t* text) noexcept {
  if (text == nullptr) {
    return true;
  }
  for (const wchar_t* p = text; *p != L'\0'; ++p) {
    if (*p != L' ' && *p != L'\t') {
      return false;
    }
  }
  return true;
}
#endif

}  // namespace

qcore::result<std::optional<std::string>> parse_command_line_args(
    std::span<const std::string_view> args) {
  if (args.empty()) {
    return qcore::result<std::optional<std::string>>::ok(std::nullopt);
  }
  if (args.size() == 2 && args[0] == "--open") {
    return validate_candidate_path(args[1]);
  }
  if (args.size() == 1) {
    // Unknown flags (or bare "--open" without a path) are ignored and never
    // treated as a document path (Stage 1C rule 43).
    if (!args[0].empty() && args[0][0] == '-') {
      return qcore::result<std::optional<std::string>>::ok(std::nullopt);
    }
    return validate_candidate_path(args[0]);
  }
  // Everything else is ignored, never treated as a path (Stage 1C rule 43).
  return qcore::result<std::optional<std::string>>::ok(std::nullopt);
}

qcore::result<std::optional<launch_request>> parse_launch_args(
    std::span<const std::string_view> args) {
  if (args.size() == 1 && is_protocol_url(args[0])) {
    auto parsed = parse_protocol_url(args[0]);
    if (!parsed.has_value()) {
      return qcore::result<std::optional<launch_request>>::err(parsed.error());
    }
    const parsed_protocol_url url = std::move(parsed).take_value();
    return qcore::result<std::optional<launch_request>>::ok(
        launch_request{url.path, url.doc_type, "protocol"});
  }
  auto path_res = parse_command_line_args(args);
  if (!path_res.has_value()) {
    return qcore::result<std::optional<launch_request>>::err(path_res.error());
  }
  const std::optional<std::string> path = std::move(path_res).take_value();
  if (!path.has_value()) {
    return qcore::result<std::optional<launch_request>>::ok(std::nullopt);
  }
  return qcore::result<std::optional<launch_request>>::ok(
      launch_request{path.value_or(std::string{}), {}, "shell"});
}

#ifdef _WIN32
qcore::result<std::optional<std::string>> parse_command_line_win32(
    const wchar_t* command_line) {
  if (is_all_whitespace(command_line)) {
    return qcore::result<std::optional<std::string>>::ok(std::nullopt);
  }
  // Prepend a synthetic argv[0] so CommandLineToArgvW applies standard
  // argument-parsing rules (rather than argv[0]'s special quoting rules)
  // to the first real argument.
  const std::wstring full =
      std::wstring(L"qassimz-host.exe ") + std::wstring(command_line);
  int argc = 0;
  const local_free_argv argv(::CommandLineToArgvW(full.c_str(), &argc));
  if (argv.ptr == nullptr || argc <= 1) {
    return qcore::result<std::optional<std::string>>::ok(std::nullopt);
  }
  std::vector<std::string> owned;
  owned.reserve(static_cast<std::size_t>(argc - 1));
  for (int i = 1; i < argc; ++i) {
    owned.push_back(qcore::path_to_utf8(std::filesystem::path(argv.ptr[i])));
  }
  std::vector<std::string_view> views;
  views.reserve(owned.size());
  for (const std::string& item : owned) {
    views.emplace_back(item);
  }
  return parse_command_line_args(views);
}

qcore::result<std::optional<launch_request>> parse_launch_win32(
    const wchar_t* command_line) {
  if (is_all_whitespace(command_line)) {
    return qcore::result<std::optional<launch_request>>::ok(std::nullopt);
  }
  const std::wstring full =
      std::wstring(L"qassimz-host.exe ") + std::wstring(command_line);
  int argc = 0;
  const local_free_argv argv(::CommandLineToArgvW(full.c_str(), &argc));
  if (argv.ptr == nullptr || argc <= 1) {
    return qcore::result<std::optional<launch_request>>::ok(std::nullopt);
  }
  std::vector<std::string> owned;
  owned.reserve(static_cast<std::size_t>(argc - 1));
  for (int i = 1; i < argc; ++i) {
    owned.push_back(qcore::path_to_utf8(std::filesystem::path(argv.ptr[i])));
  }
  std::vector<std::string_view> views;
  views.reserve(owned.size());
  for (const std::string& item : owned) {
    views.emplace_back(item);
  }
  return parse_launch_args(views);
}

qcore::result<qcore::security::unique_file_handle>
open_document_readonly_no_reparse(const std::filesystem::path& path) {
  return qcore::security::open_file_no_reparse(path);
}
#endif

}  // namespace qassimz::host_app
