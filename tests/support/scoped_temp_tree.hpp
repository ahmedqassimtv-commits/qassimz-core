// REG-200: shared test support. The one place a test's cleanup catch lives.
//
// docs/ENGINE_API.md §2: a cleanup path catches everything, because it has
// nowhere to report to and its only alternative is terminating the process.
// The error_code overload suppresses filesystem errors, not an allocation
// failure while building a path, so the catch is what makes the guarantee real.
#ifndef QCORE_TESTS_SUPPORT_SCOPED_TEMP_TREE_HPP
#define QCORE_TESTS_SUPPORT_SCOPED_TEMP_TREE_HPP

#include <filesystem>
#include <system_error>
#include <utility>

namespace qcore::testing {

// Removes `path` — a file, or a directory and everything under it — and says
// whether it is gone. Never throws. Returns false when the removal did not
// complete, so a caller that keeps a diagnostic line can still write it; a
// caller that does not can ignore the result.
[[nodiscard]] inline bool remove_tree(
    const std::filesystem::path& path) noexcept {
  try {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    return !ec;
  } catch (...) {
    return false;
  }
}

// Holds a path and removes it on scope exit. Naming stays with the caller on
// purpose: the uniqueness rules differ per test binary — one needs a
// per-process tag because a bare counter collided across parallel ctest runs
// and one process's cleanup deleted another's file mid-test, another derives
// its name from the gtest seed — and a shared scheme would put that flake back.
class scoped_temp_tree {
 public:
  explicit scoped_temp_tree(std::filesystem::path path) noexcept
      : path_(std::move(path)) {}
  ~scoped_temp_tree() noexcept { static_cast<void>(remove_tree(path_)); }
  scoped_temp_tree(const scoped_temp_tree&) = delete;
  scoped_temp_tree& operator=(const scoped_temp_tree&) = delete;
  scoped_temp_tree(scoped_temp_tree&&) = delete;
  scoped_temp_tree& operator=(scoped_temp_tree&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const noexcept {
    return path_;
  }
  // Removes now and reports the outcome, for a guard whose destructor keeps a
  // diagnostic line.
  [[nodiscard]] bool cleanup() noexcept { return remove_tree(path_); }

 private:
  std::filesystem::path path_;
};

}  // namespace qcore::testing

#endif  // QCORE_TESTS_SUPPORT_SCOPED_TEMP_TREE_HPP
