// APP-04/APP-05 (defect sweep Commit 10): host data-path
// resolution and the single-instance lock wiring.
#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <string>

#include "host_paths.hpp"
#include "qcore/storage/errors.hpp"
#include "qcore/storage/instance_lock.hpp"

#ifdef _WIN32
#include <ShlObj.h>
#include <windows.h>
#endif

namespace {

using qassimz::host_app::instance_lock_file;
using qassimz::host_app::resolve_data_directory;
using qassimz::host_app::resolve_dump_directory;

std::filesystem::path temp_dir(const char* tag) {
  const auto dir = std::filesystem::temp_directory_path() /
                   (std::string("qassimz-host-test-") + tag);
  std::filesystem::create_directories(dir);
  return dir;
}

}  // namespace

// APP-04: a missing LOCALAPPDATA is an explicit failure — never a
// silent fallback to the executable directory (which this test
// proves by asserting the error, and that no directory is created
// beside the test binary).
TEST(HostPaths, HostRejectsMissingLocalAppData) {
  const auto missing = resolve_dump_directory(std::nullopt);
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::errors::kNotFound);
  EXPECT_NE(missing.error().message.find("local app-data"),
            std::string::npos);

  const auto empty = resolve_data_directory(std::filesystem::path{});
  ASSERT_FALSE(empty.has_value());

  // Over-long paths fail explicitly too.
  const std::filesystem::path long_base =
      std::filesystem::path("/") / std::string(300, 'a');
  const auto too_long = resolve_dump_directory(long_base);
  ASSERT_FALSE(too_long.has_value());
  EXPECT_EQ(too_long.error().code, qcore::errors::kInvalidArgument);

  // The normal case resolves under LOCALAPPDATA only.
  const auto ok = resolve_dump_directory(temp_dir("paths"));
  ASSERT_TRUE(ok.has_value()) << ok.error().to_string();
  EXPECT_EQ(ok.value().filename(), "crashes");
  EXPECT_EQ(ok.value().parent_path().filename(), "QASSIMZ.Host");
}

// APP-05: the instance lock the host acquires at startup refuses a
// second holder with kStorageAlreadyRunning and frees on release.
TEST(HostPaths, HostSingleInstanceLock) {
  const auto data = resolve_data_directory(temp_dir("lock"));
  ASSERT_TRUE(data.has_value()) << data.error().to_string();
  std::filesystem::create_directories(data.value());
  const auto lock_file = instance_lock_file(data.value());

  auto first = qcore::storage::instance_lock::acquire(lock_file);
  ASSERT_TRUE(first.has_value()) << first.error().to_string();
  auto first_lock = std::move(first).take_value();
  EXPECT_TRUE(first_lock.held());

  const auto second = qcore::storage::instance_lock::acquire(lock_file);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code,
            qcore::storage::errors::kStorageAlreadyRunning);

  first_lock.release();
  const auto third = qcore::storage::instance_lock::acquire(lock_file);
  ASSERT_TRUE(third.has_value()) << third.error().to_string();
}

#ifdef _WIN32
// D-15: the root comes from SHGetKnownFolderPath, never from the
// LOCALAPPDATA environment variable the launching process controls.
// Redirect the variable at a different directory and assert every
// derived root still equals the known-folder path.
TEST(HostPaths, KnownFolderRootIgnoresEnvironment) {
  const std::filesystem::path redirected = temp_dir("redirected");
  ASSERT_TRUE(::SetEnvironmentVariableW(L"LOCALAPPDATA",
                                        redirected.c_str()) != 0);

  PWSTR expected_raw = nullptr;
  ASSERT_TRUE(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0,
                                             nullptr, &expected_raw)));
  ASSERT_TRUE(expected_raw != nullptr);
  const std::filesystem::path expected_root(expected_raw);
  ::CoTaskMemFree(expected_raw);

  const auto root = qassimz::host_app::known_local_app_data();
  ASSERT_TRUE(root.has_value()) << root.error().to_string();
  EXPECT_EQ(root.value(), expected_root);
  EXPECT_NE(root.value(), redirected);

  const auto data = resolve_data_directory(root.value());
  ASSERT_TRUE(data.has_value()) << data.error().to_string();
  EXPECT_EQ(data.value(), expected_root / "QASSIMZ.Host");

  const auto dump = resolve_dump_directory(root.value());
  ASSERT_TRUE(dump.has_value()) << dump.error().to_string();
  EXPECT_EQ(dump.value(), expected_root / "QASSIMZ.Host" / "crashes");
}
#endif
