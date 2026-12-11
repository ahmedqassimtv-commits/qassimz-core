// REG-201: direct coverage for the shared cleanup helper in
// tests/support/scoped_temp_tree.hpp. Until now nothing called remove_tree
// directly: the converted guards only ever removed trees that could be
// removed, so its false return and the "cleanup did not complete" line a
// reporting guard prints were never executed.
//
// The helper is test support shared by five modules and has no module of its
// own, so its test lives in this module's portable test binary: it uses
// nothing from qcore-base, and it runs on both platforms.

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>

#include "scoped_temp_tree.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

namespace fs = std::filesystem;

// A path under the system temp directory that no other test in this binary
// uses: the suite name, the test name and the run's random seed.
fs::path unique_root(const char* tag) {
  const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
  return fs::temp_directory_path() /
         (std::string("qcore_remove_tree_") + tag + "_" + info->name() + "_" +
          std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
}

void write_file(const fs::path& path, const char* text) {
  std::ofstream file(path);
  ASSERT_TRUE(file.is_open()) << path.string();
  file << text;
}

// The reporting idiom the three guards in the security tests use: call the
// helper, and print one line when it says the removal did not complete. Those
// guards are file-local, so this is the copy that makes the printed line
// reachable from a test.
class reporting_guard {
 public:
  explicit reporting_guard(fs::path path) : path_(std::move(path)) {}
  ~reporting_guard() noexcept {
    if (!qcore::testing::remove_tree(path_)) {
      std::fprintf(stderr, "reporting_guard: cleanup did not complete\n");
    }
  }
  reporting_guard(const reporting_guard&) = delete;
  reporting_guard& operator=(const reporting_guard&) = delete;
  reporting_guard(reporting_guard&&) = delete;
  reporting_guard& operator=(reporting_guard&&) = delete;

 private:
  fs::path path_;
};

// A path that was never created: remove_all sets no error for a missing path,
// so the helper reports success and a guard that checks the bool stays quiet.
TEST(ScopedTempTree, PathThatNeverExistedReportsSuccess) {
  const fs::path path = unique_root("missing") / "never_created";
  ASSERT_FALSE(fs::exists(path));
  EXPECT_TRUE(qcore::testing::remove_tree(path));
}

// The ordinary case the converted guards rely on: a tree with a nested file
// goes away and the helper says so.
TEST(ScopedTempTree, TreeIsRemovedAndReportsSuccess) {
  const fs::path root = unique_root("tree");
  std::error_code ec;
  ASSERT_TRUE(fs::create_directories(root / "a" / "b", ec)) << ec.message();
  write_file(root / "a" / "b" / "payload.txt", "payload");
  ASSERT_TRUE(fs::exists(root / "a" / "b" / "payload.txt"));

  EXPECT_TRUE(qcore::testing::remove_tree(root));
  EXPECT_FALSE(fs::exists(root));
}

// The line must not appear when the removal completes. That is what makes it
// a diagnostic: the merge owner's claim that the success path prints nothing
// is asserted here rather than assumed.
TEST(ScopedTempTree, ReportingGuardIsSilentWhenTheRemovalCompletes) {
  const fs::path root = unique_root("quiet");
  std::error_code ec;
  ASSERT_TRUE(fs::create_directories(root / "inner", ec)) << ec.message();

  ::testing::internal::CaptureStderr();
  {
    const reporting_guard guard{root};
  }
  const std::string captured = ::testing::internal::GetCapturedStderr();

  EXPECT_EQ(captured.find("cleanup did not complete"), std::string::npos)
      << "captured stderr: " << captured;
  EXPECT_FALSE(fs::exists(root));
}

#ifdef _WIN32

// A file opened without FILE_SHARE_DELETE cannot be removed or renamed while
// the handle is open, so removing its parent has to fail. This is the way to
// make the helper return false on demand.
HANDLE hold_without_share_delete(const fs::path& path) {
  return ::CreateFileW(path.c_str(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

TEST(ScopedTempTree, FileHeldWithoutShareDeleteMakesTheParentFail) {
  const fs::path root = unique_root("locked");
  std::error_code ec;
  ASSERT_TRUE(fs::create_directories(root / "inner", ec)) << ec.message();
  const fs::path held = root / "inner" / "held.bin";
  write_file(held, "held");

  const HANDLE handle = hold_without_share_delete(held);
  ASSERT_NE(handle, INVALID_HANDLE_VALUE)
      << "cannot hold the file open, error " << ::GetLastError();

  EXPECT_FALSE(qcore::testing::remove_tree(root));
  // The file under the lock is still there: the failure is a failed removal,
  // not a removal that reported success.
  EXPECT_TRUE(fs::exists(held));

  EXPECT_NE(::CloseHandle(handle), FALSE);
  EXPECT_TRUE(qcore::testing::remove_tree(root));
  EXPECT_FALSE(fs::exists(root));
}

// The false path of a reporting guard: the removal fails and the guard's line
// reaches stderr. This is the branch nothing executed before this test.
TEST(ScopedTempTree, ReportingGuardPrintsWhenTheRemovalFails) {
  const fs::path root = unique_root("noisy");
  std::error_code ec;
  ASSERT_TRUE(fs::create_directories(root / "inner", ec)) << ec.message();
  const fs::path held = root / "inner" / "held.bin";
  write_file(held, "held");

  const HANDLE handle = hold_without_share_delete(held);
  ASSERT_NE(handle, INVALID_HANDLE_VALUE)
      << "cannot hold the file open, error " << ::GetLastError();

  ::testing::internal::CaptureStderr();
  {
    const reporting_guard guard{root};
  }
  const std::string captured = ::testing::internal::GetCapturedStderr();

  EXPECT_NE(captured.find("reporting_guard: cleanup did not complete"),
            std::string::npos)
      << "captured stderr: " << captured;
  EXPECT_TRUE(fs::exists(held));

  EXPECT_NE(::CloseHandle(handle), FALSE);
  EXPECT_TRUE(qcore::testing::remove_tree(root));
  EXPECT_FALSE(fs::exists(root));
}

#endif  // _WIN32

}  // namespace
