// Document router stub, uninstall manifest, and Win32 per-user HKCU
// association tests (ORDER 54, Stage 1, PR 4 — rules 44 and 45).
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>

#include "association_win32.hpp"
#include "document_router.hpp"
#include "host_paths.hpp"
#include "qcore/error.hpp"
#include "qcore/host/activation.hpp"
#include "qcore/path_text.hpp"

#if defined(_WIN32)
#include <windows.h>

#include "qcore/security/process_hardening.hpp"
#include "qcore/storage/instance_lock.hpp"
#endif

namespace {

using qassimz::host_app::read_uninstall_manifest;
using qassimz::host_app::stage1_document_router;
using qassimz::host_app::uninstall_manifest;
using qassimz::host_app::write_uninstall_manifest;

class temp_dir {
 public:
  temp_dir() {
    static std::atomic<int> counter{0};
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("qassimz-pr4-test-" + std::to_string(stamp) + "-" +
             std::to_string(counter.fetch_add(1)));
    std::filesystem::create_directories(path_);
  }

  ~temp_dir() {
    std::error_code ec;
    try {
      std::filesystem::remove_all(path_, ec);
    } catch (...) {
      ec.clear();
    }
  }

  temp_dir(const temp_dir&) = delete;
  temp_dir& operator=(const temp_dir&) = delete;
  temp_dir(temp_dir&&) = delete;
  temp_dir& operator=(temp_dir&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

void write_text(const std::filesystem::path& file, std::string_view text) {
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.good());
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.flush();
  ASSERT_TRUE(out.good());
}

TEST(DocumentRouterStub, ValidManifestRoutesKnownDocType) {
  temp_dir dir;
  const std::filesystem::path manifest = dir.path() / "qdt.json";
  write_text(manifest,
             R"({"qdt_version":1,"doc_type":"qassimz.hub.workspace"})");

  stage1_document_router router;
  const auto routed = router.route_document(manifest);
  ASSERT_TRUE(routed.has_value()) << routed.error().to_string();
  EXPECT_EQ(routed.value().qdt_version, 1);
  EXPECT_EQ(routed.value().doc_type, "qassimz.hub.workspace");
  EXPECT_EQ(routed.value().target_app, "QASSIMZ.Host");
}

TEST(DocumentRouterStub, RefusesMissingManifest) {
  temp_dir dir;
  stage1_document_router router;
  const auto routed = router.route_document(dir.path() / "missing.json");
  ASSERT_FALSE(routed.has_value());
  EXPECT_EQ(routed.error().code, qcore::errors::kNotFound);
  EXPECT_FALSE(routed.error().message.empty());
}

TEST(DocumentRouterStub, RefusesUnreadableAndMalformedManifest) {
  temp_dir dir;
  stage1_document_router router;

  // Directory instead of regular file.
  const auto dir_res = router.route_document(dir.path());
  ASSERT_FALSE(dir_res.has_value());
  EXPECT_EQ(dir_res.error().code, qcore::errors::kIoError);

  // Malformed JSON.
  const std::filesystem::path bad = dir.path() / "broken.json";
  write_text(bad, "{not valid json");
  const auto bad_res = router.route_document(bad);
  ASSERT_FALSE(bad_res.has_value());
  EXPECT_EQ(bad_res.error().code, qcore::errors::kInvalidArgument);
}

TEST(DocumentRouterStub, RefusesUnknownDocType) {
  temp_dir dir;
  const std::filesystem::path manifest = dir.path() / "unknown.json";
  write_text(manifest,
             R"({"qdt_version":1,"doc_type":"com.example.unknown"})");

  stage1_document_router router;
  const auto routed = router.route_document(manifest);
  ASSERT_FALSE(routed.has_value());
  EXPECT_EQ(routed.error().code, qcore::errors::kUnsupported);
  EXPECT_NE(routed.error().message.find("com.example.unknown"),
            std::string::npos);
}

TEST(DocumentRouterStub, RefusesManifestCarryingArray) {
  temp_dir dir;
  const std::filesystem::path manifest = dir.path() / "with_array.json";
  write_text(
      manifest,
      R"({"qdt_version":1,"doc_type":"qassimz.hub.workspace","items":[1,2]})");

  stage1_document_router router;
  const auto routed = router.route_document(manifest);
  ASSERT_FALSE(routed.has_value());
  EXPECT_EQ(routed.error().code, qcore::errors::kInvalidArgument);
}

TEST(UninstallManifest, WriteAndReadRoundTrip) {
  temp_dir dir;
  const std::filesystem::path path = dir.path() / "uninstall.txt";
  uninstall_manifest manifest;
  manifest.created_keys = {
      "Software\\Classes\\QassimzTest\\.qdt",
      "Software\\Classes\\QassimzTest\\.qdt\\OpenWithProgids",
      "Software\\Classes\\QassimzTest\\qassimz",
  };
  ASSERT_TRUE(write_uninstall_manifest(path, manifest).has_value());
  const auto loaded = read_uninstall_manifest(path);
  ASSERT_TRUE(loaded.has_value()) << loaded.error().to_string();
  EXPECT_EQ(loaded.value(), manifest);
}

#if defined(_WIN32)

namespace {

bool hkcu_key_exists(const std::string& subkey_utf8) {
  const std::wstring wide = qcore::path_from_utf8(subkey_utf8).wstring();
  HKEY key = nullptr;
  const LSTATUS status =
      ::RegOpenKeyExW(HKEY_CURRENT_USER, wide.c_str(), 0, KEY_READ, &key);
  if (status == ERROR_SUCCESS) {
    ::RegCloseKey(key);
    return true;
  }
  return false;
}

std::string read_hkcu_default_sz(const std::string& subkey_utf8) {
  const std::wstring wide = qcore::path_from_utf8(subkey_utf8).wstring();
  HKEY key = nullptr;
  if (::RegOpenKeyExW(HKEY_CURRENT_USER, wide.c_str(), 0, KEY_READ, &key) !=
      ERROR_SUCCESS) {
    return {};
  }
  DWORD type = 0;
  DWORD bytes = 0;
  std::wstring out;
  if (::RegQueryValueExW(key, nullptr, nullptr, &type, nullptr, &bytes) ==
          ERROR_SUCCESS &&
      type == REG_SZ && bytes >= sizeof(wchar_t)) {
    out.resize(bytes / sizeof(wchar_t));
    if (::RegQueryValueExW(key, nullptr, nullptr, &type,
                           reinterpret_cast<BYTE*>(out.data()),
                           &bytes) == ERROR_SUCCESS) {
      while (!out.empty() && out.back() == L'\0') {
        out.pop_back();
      }
    } else {
      out.clear();
    }
  }
  ::RegCloseKey(key);
  return qcore::path_to_utf8(std::filesystem::path(out));
}

}  // namespace

TEST(AssociationWin32,
     RegistersUnderTestSubkeyRecordsManifestAndRemovesExactlyCreatedKeys) {
  temp_dir dir;
  const std::string stamp = std::to_string(::GetCurrentProcessId()) + "_" +
                            std::to_string(
                                std::chrono::steady_clock::now()
                                    .time_since_epoch()
                                    .count());
  const std::string parent_root =
      "Software\\Classes\\QassimzTestParent_" + stamp;
  const std::string sentinel_key = parent_root + "\\SentinelOtherApp";
  const std::string assoc_root = parent_root + "\\Assoc";

  // Pre-create parent_root and a sibling sentinel key that MUST survive
  // uninstallation untouched.
  HKEY h_sentinel = nullptr;
  ASSERT_EQ(::RegCreateKeyExW(
                HKEY_CURRENT_USER,
                qcore::path_from_utf8(sentinel_key).wstring().c_str(), 0,
                nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr,
                &h_sentinel, nullptr),
            ERROR_SUCCESS);
  if (h_sentinel != nullptr) {
    ::RegCloseKey(h_sentinel);
  }

  qassimz::host_app::association_options opts;
  opts.classes_root_subkey = assoc_root;
  opts.executable_path = dir.path() / "qassimz-host.exe";
  opts.manifest_path = dir.path() / "uninstall_associations.txt";

  const auto registered =
      qassimz::host_app::register_per_user_associations(opts);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();
  const uninstall_manifest& manifest = registered.value();
  EXPECT_FALSE(manifest.created_keys.empty());
  for (const std::string& key : manifest.created_keys) {
    EXPECT_TRUE(hkcu_key_exists(key)) << "missing key: " << key;
  }
  EXPECT_TRUE(hkcu_key_exists(assoc_root + "\\.qdt\\OpenWithProgids"));
  EXPECT_TRUE(
      hkcu_key_exists(assoc_root + "\\QASSIMZ.Document\\shell\\open\\command"));
  EXPECT_TRUE(hkcu_key_exists(assoc_root + "\\qassimz\\shell\\open\\command"));

  const auto unregistered =
      qassimz::host_app::unregister_per_user_associations(opts.manifest_path);
  ASSERT_TRUE(unregistered.has_value()) << unregistered.error().to_string();
  for (const std::string& key : manifest.created_keys) {
    EXPECT_FALSE(hkcu_key_exists(key)) << "key not removed: " << key;
  }
  EXPECT_TRUE(hkcu_key_exists(sentinel_key));

  // Clean up test sentinel and parent root.
  ::RegDeleteKeyW(HKEY_CURRENT_USER,
                  qcore::path_from_utf8(sentinel_key).wstring().c_str());
  ::RegDeleteKeyW(HKEY_CURRENT_USER,
                  qcore::path_from_utf8(parent_root).wstring().c_str());
}

TEST(AssociationWin32, RegisteredCommandLineQuotesSpacesAndArabicPath) {
  temp_dir dir;
  const std::string stamp = std::to_string(::GetCurrentProcessId()) + "_" +
                            std::to_string(
                                std::chrono::steady_clock::now()
                                    .time_since_epoch()
                                    .count());
  const std::string assoc_root =
      "Software\\Classes\\QassimzTestQuote_" + stamp;
  const std::filesystem::path arabic_space_exe =
      dir.path() /
      qcore::path_from_utf8("My App \xD9\x82\xD8\xA7\xD8\xB3\xD9\x85") /
      "qassimz-host.exe";

  qassimz::host_app::association_options opts;
  opts.classes_root_subkey = assoc_root;
  opts.executable_path = arabic_space_exe;
  opts.manifest_path = dir.path() / "uninstall_quote.txt";

  const auto registered =
      qassimz::host_app::register_per_user_associations(opts);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();

  const std::string expected_cmd =
      qassimz::host_app::format_association_command_utf8(
          qcore::path_to_utf8(arabic_space_exe));
  EXPECT_EQ(
      read_hkcu_default_sz(assoc_root +
                           "\\QASSIMZ.Document\\shell\\open\\command"),
      expected_cmd);
  EXPECT_EQ(read_hkcu_default_sz(assoc_root + "\\qassimz\\shell\\open\\command"),
            expected_cmd);

  ASSERT_TRUE(
      qassimz::host_app::unregister_per_user_associations(opts.manifest_path)
          .has_value());
}

TEST(AssociationWin32, ProtocolUrlEndToEndProducesProtocolOriginRecord) {
  temp_dir dir;
  auto lock = qcore::storage::instance_lock::acquire(
      qassimz::host_app::instance_lock_file(dir.path()));
  ASSERT_TRUE(lock.has_value()) << lock.error().to_string();

  const std::string proto_url =
      "qassimz://open?type=qassimz.hub.workspace&path=C%3A%5CDocs%5Cnote.qdt";
  const std::wstring wide_root = dir.path().wstring();
  ASSERT_EQ(::SetEnvironmentVariableW(L"QCORE_HANDOFF_PROBE_ROOT",
                                      wide_root.c_str()),
            TRUE);

  const std::wstring cmd =
      qcore::path_from_utf8(std::string("\"") + QCORE_HANDOFF_PROBE_PATH +
                            "\" \"" + proto_url + "\"")
          .wstring();
  std::wstring mutable_cmd = cmd;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION pi{};
  const BOOL created = ::CreateProcessW(nullptr, mutable_cmd.data(), nullptr,
                                        nullptr, FALSE, 0, nullptr, nullptr,
                                        &startup, &pi);
  ASSERT_EQ(created, TRUE);
  qcore::security::unique_file_handle proc_handle{pi.hProcess};
  qcore::security::unique_file_handle thread_handle{pi.hThread};

  std::optional<qcore::host::activation_request> received;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (std::chrono::steady_clock::now() < deadline) {
    auto taken = qcore::host::take_record(dir.path());
    if (taken.has_value() && taken.value().has_value()) {
      received = std::move(taken).take_value();
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{25});
  }

  ASSERT_EQ(::WaitForSingleObject(
                static_cast<HANDLE>(proc_handle.native_handle()), 10000),
            WAIT_OBJECT_0);
  DWORD exit_code = 99;
  ASSERT_EQ(::GetExitCodeProcess(
                static_cast<HANDLE>(proc_handle.native_handle()), &exit_code),
            TRUE);
  ::SetEnvironmentVariableW(L"QCORE_HANDOFF_PROBE_ROOT", nullptr);

  EXPECT_EQ(exit_code, 0U);
  ASSERT_TRUE(received.has_value());
  const qcore::host::activation_request req =
      received.value_or(qcore::host::activation_request{});
  EXPECT_EQ(req.origin, "protocol");
  EXPECT_EQ(req.doc_type, "qassimz.hub.workspace");
  EXPECT_EQ(req.path, "C:\\Docs\\note.qdt");
}

TEST(AssociationWin32, RejectsClassesRootPrefixBypass) {
  temp_dir dir;
  qassimz::host_app::association_options opts;
  opts.classes_root_subkey = "Software\\ClassesEvil";
  opts.executable_path = dir.path() / "qassimz-host.exe";
  opts.manifest_path = dir.path() / "uninstall_bypass.txt";

  const auto res = qassimz::host_app::register_per_user_associations(opts);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::errors::kInvalidArgument);
}

TEST(AssociationWin32, RejectsClassesRootWithParentTraversal) {
  temp_dir dir;
  qassimz::host_app::association_options opts;
  opts.classes_root_subkey = "Software\\Classes\\..\\Evil";
  opts.executable_path = dir.path() / "qassimz-host.exe";
  opts.manifest_path = dir.path() / "uninstall_traversal.txt";

  const auto res = qassimz::host_app::register_per_user_associations(opts);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::errors::kInvalidArgument);
}

#endif  // defined(_WIN32)

}  // namespace
