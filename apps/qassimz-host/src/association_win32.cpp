#include "association_win32.hpp"

#include <cstdint>
#include <fstream>
#include <sstream>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/path_text.hpp"
#include "qcore/storage/atomic_file.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace qassimz::host_app {
namespace {

constexpr const char* kLogSource = "qassimz.host.association";
constexpr std::string_view kManifestHeader = "QASSIMZ-UNINSTALL-MANIFEST-V1";

#ifdef _WIN32
struct unique_reg_key {
  HKEY key = nullptr;

  unique_reg_key() = default;
  ~unique_reg_key() noexcept {
    if (key != nullptr) {
      ::RegCloseKey(key);
    }
  }
  unique_reg_key(const unique_reg_key&) = delete;
  unique_reg_key& operator=(const unique_reg_key&) = delete;
  unique_reg_key(unique_reg_key&&) = delete;
  unique_reg_key& operator=(unique_reg_key&&) = delete;
};

[[nodiscard]] std::wstring utf8_to_wide_strict(std::string_view utf8) {
  return qcore::path_from_utf8(utf8).wstring();
}

[[nodiscard]] qcore::result<void> create_hkcu_key_and_record(
    const std::string& subkey_utf8, uninstall_manifest& manifest,
    unique_reg_key& out_key) {
  const std::wstring subkey_wide = utf8_to_wide_strict(subkey_utf8);
  DWORD disposition = 0;
  const LSTATUS status = ::RegCreateKeyExW(
      HKEY_CURRENT_USER, subkey_wide.c_str(), 0, nullptr,
      REG_OPTION_NON_VOLATILE, KEY_WRITE | KEY_READ, nullptr, &out_key.key,
      &disposition);
  if (status != ERROR_SUCCESS) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError,
        "RegCreateKeyExW failed for HKCU\\" + subkey_utf8 + " (error " +
            std::to_string(status) + ")",
        kLogSource));
  }
  if (disposition == REG_CREATED_NEW_KEY) {
    manifest.created_keys.push_back(subkey_utf8);
  }
  return qcore::result<void>::ok();
}

[[nodiscard]] qcore::result<void> set_reg_sz(HKEY key, const wchar_t* name,
                                             const std::wstring& value,
                                             const std::string& subkey_utf8) {
  const auto byte_count =
      static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
  const LSTATUS status = ::RegSetValueExW(
      key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
      byte_count);
  if (status != ERROR_SUCCESS) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError,
        "RegSetValueExW failed for HKCU\\" + subkey_utf8 + " (error " +
            std::to_string(status) + ")",
        kLogSource));
  }
  return qcore::result<void>::ok();
}

// Ensures every prefix component under `root_subkey` is created one segment at
// a time so every newly created key is recorded in creation order.
[[nodiscard]] qcore::result<void> ensure_subkey_chain(
    const std::string& root_subkey,
    const std::vector<std::string>& relative_segments,
    uninstall_manifest& manifest, unique_reg_key& leaf_key) {
  std::string current = root_subkey;
  for (std::size_t i = 0; i < relative_segments.size(); ++i) {
    current += "\\";
    current += relative_segments[i];
    unique_reg_key step_key;
    const auto created = create_hkcu_key_and_record(current, manifest, step_key);
    if (!created.has_value()) {
      return created;
    }
    if (i + 1 == relative_segments.size()) {
      leaf_key.key = step_key.key;
      step_key.key = nullptr;
    }
  }
  return qcore::result<void>::ok();
}
#endif

}  // namespace

std::string format_association_command_utf8(
    std::string_view executable_path_utf8) {
  std::string cmd;
  cmd.reserve(executable_path_utf8.size() + 8);
  cmd.push_back('"');
  cmd.append(executable_path_utf8);
  cmd.append("\" \"%1\"");
  return cmd;
}

qcore::result<void> write_uninstall_manifest(
    const std::filesystem::path& manifest_path,
    const uninstall_manifest& manifest) {
  if (manifest_path.empty()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "uninstall manifest path is empty",
        kLogSource));
  }
  std::string content;
  content.append(kManifestHeader);
  content.push_back('\n');
  for (const std::string& key : manifest.created_keys) {
    content.append(key);
    content.push_back('\n');
  }
  const std::vector<std::uint8_t> bytes(content.begin(), content.end());
  return qcore::storage::write_file_atomic(manifest_path, bytes);
}

qcore::result<uninstall_manifest> read_uninstall_manifest(
    const std::filesystem::path& manifest_path) {
  if (manifest_path.empty()) {
    return qcore::result<uninstall_manifest>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "uninstall manifest path is empty",
        kLogSource));
  }
  std::ifstream input(manifest_path, std::ios::binary);
  if (!input.good()) {
    return qcore::result<uninstall_manifest>::err(qcore::make_error(
        qcore::errors::kNotFound,
        "uninstall manifest could not be opened", kLogSource));
  }
  std::string header;
  if (!std::getline(input, header)) {
    return qcore::result<uninstall_manifest>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "uninstall manifest is empty", kLogSource));
  }
  if (!header.empty() && header.back() == '\r') {
    header.pop_back();
  }
  if (header != kManifestHeader) {
    return qcore::result<uninstall_manifest>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "uninstall manifest has an unrecognized header", kLogSource));
  }
  uninstall_manifest manifest;
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (!line.empty()) {
      manifest.created_keys.push_back(std::move(line));
    }
  }
  return qcore::result<uninstall_manifest>::ok(std::move(manifest));
}

#ifdef _WIN32
qcore::result<uninstall_manifest> register_per_user_associations(
    const association_options& options) {
  const bool valid_root =
      options.classes_root_subkey == "Software\\Classes" ||
      options.classes_root_subkey.rfind("Software\\Classes\\", 0) == 0;
  if (!valid_root ||
      options.classes_root_subkey.find("..") != std::string::npos) {
    return qcore::result<uninstall_manifest>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "association root must be under HKCU\\Software\\Classes", kLogSource));
  }
  if (options.executable_path.empty()) {
    return qcore::result<uninstall_manifest>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "executable path is empty",
        kLogSource));
  }
  if (options.manifest_path.empty()) {
    return qcore::result<uninstall_manifest>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "uninstall manifest path is empty",
        kLogSource));
  }

  uninstall_manifest manifest;
  // Ensure the root subkey itself exists (recorded if newly created, e.g. for
  // a test-only subkey under Software\Classes).
  {
    unique_reg_key root_key;
    const auto root_res =
        create_hkcu_key_and_record(options.classes_root_subkey, manifest,
                                   root_key);
    if (!root_res.has_value()) {
      return qcore::result<uninstall_manifest>::err(root_res.error());
    }
  }

  const std::string exe_utf8 = qcore::path_to_utf8(options.executable_path);
  const std::wstring command_wide =
      utf8_to_wide_strict(format_association_command_utf8(exe_utf8));

  // 1. .qdt extension: register only in OpenWithProgids so we never steal an
  //    existing default handler (ORDER 54 rule 68 / PR 4 rule 43).
  {
    unique_reg_key open_with_key;
    const auto res = ensure_subkey_chain(
        options.classes_root_subkey, {".qdt", "OpenWithProgids"}, manifest,
        open_with_key);
    if (!res.has_value()) {
      return qcore::result<uninstall_manifest>::err(res.error());
    }
    const auto set_res = set_reg_sz(
        open_with_key.key, L"QASSIMZ.Document", L"",
        options.classes_root_subkey + "\\.qdt\\OpenWithProgids");
    if (!set_res.has_value()) {
      return qcore::result<uninstall_manifest>::err(set_res.error());
    }
  }

  // 2. ProgID QASSIMZ.Document\shell\open\command.
  {
    unique_reg_key progid_key;
    const auto res = ensure_subkey_chain(
        options.classes_root_subkey, {"QASSIMZ.Document"}, manifest,
        progid_key);
    if (!res.has_value()) {
      return qcore::result<uninstall_manifest>::err(res.error());
    }
    const auto set_desc = set_reg_sz(
        progid_key.key, nullptr, L"QASSIMZ Document",
        options.classes_root_subkey + "\\QASSIMZ.Document");
    if (!set_desc.has_value()) {
      return qcore::result<uninstall_manifest>::err(set_desc.error());
    }
  }
  {
    unique_reg_key cmd_key;
    const auto res = ensure_subkey_chain(
        options.classes_root_subkey,
        {"QASSIMZ.Document", "shell", "open", "command"}, manifest, cmd_key);
    if (!res.has_value()) {
      return qcore::result<uninstall_manifest>::err(res.error());
    }
    const auto set_cmd = set_reg_sz(
        cmd_key.key, nullptr, command_wide,
        options.classes_root_subkey +
            "\\QASSIMZ.Document\\shell\\open\\command");
    if (!set_cmd.has_value()) {
      return qcore::result<uninstall_manifest>::err(set_cmd.error());
    }
  }

  // 3. Protocol qassimz:// under HKCU\<root>\qassimz.
  {
    unique_reg_key proto_key;
    const auto res = ensure_subkey_chain(
        options.classes_root_subkey, {"qassimz"}, manifest, proto_key);
    if (!res.has_value()) {
      return qcore::result<uninstall_manifest>::err(res.error());
    }
    const auto set_desc = set_reg_sz(
        proto_key.key, nullptr, L"URL:QASSIMZ Protocol",
        options.classes_root_subkey + "\\qassimz");
    if (!set_desc.has_value()) {
      return qcore::result<uninstall_manifest>::err(set_desc.error());
    }
    const auto set_proto = set_reg_sz(
        proto_key.key, L"URL Protocol", L"",
        options.classes_root_subkey + "\\qassimz");
    if (!set_proto.has_value()) {
      return qcore::result<uninstall_manifest>::err(set_proto.error());
    }
  }
  {
    unique_reg_key proto_cmd_key;
    const auto res = ensure_subkey_chain(
        options.classes_root_subkey, {"qassimz", "shell", "open", "command"},
        manifest, proto_cmd_key);
    if (!res.has_value()) {
      return qcore::result<uninstall_manifest>::err(res.error());
    }
    const auto set_cmd = set_reg_sz(
        proto_cmd_key.key, nullptr, command_wide,
        options.classes_root_subkey + "\\qassimz\\shell\\open\\command");
    if (!set_cmd.has_value()) {
      return qcore::result<uninstall_manifest>::err(set_cmd.error());
    }
  }

  const auto written = write_uninstall_manifest(options.manifest_path, manifest);
  if (!written.has_value()) {
    return qcore::result<uninstall_manifest>::err(written.error());
  }
  return qcore::result<uninstall_manifest>::ok(std::move(manifest));
}

qcore::result<void> unregister_per_user_associations(
    const std::filesystem::path& manifest_path) {
  auto loaded = read_uninstall_manifest(manifest_path);
  if (!loaded.has_value()) {
    return qcore::result<void>::err(loaded.error());
  }
  const uninstall_manifest manifest = std::move(loaded).take_value();
  // Delete in reverse creation order (deepest subkeys first) so only the
  // exact keys recorded by registration are removed, and nothing else.
  for (auto it = manifest.created_keys.rbegin();
       it != manifest.created_keys.rend(); ++it) {
    const std::wstring subkey_wide = utf8_to_wide_strict(*it);
    const LSTATUS status =
        ::RegDeleteKeyW(HKEY_CURRENT_USER, subkey_wide.c_str());
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kIoError,
          "RegDeleteKeyW failed for HKCU\\" + *it + " (error " +
              std::to_string(status) + ")",
          kLogSource));
    }
  }
  return qcore::result<void>::ok();
}
#endif

}  // namespace qassimz::host_app
