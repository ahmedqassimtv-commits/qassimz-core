// Tests for the Step 4 pure window geometry + state-file helpers
// (engine/qcore-host/src/detail/window_geometry.hpp,
// engine/qcore-host/src/detail/window_state.hpp) and, from REG-198, the
// window-state directory decisions (detail/state_directory.hpp) and the free
// state writer. None of them creates a window. This file is built only in
// qcore-host-tests (Windows); the tests that touch the filesystem use the
// system temp directory, and the ones that need Win32 are under _WIN32.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "detail/state_directory.hpp"
#include "detail/window_geometry.hpp"
#include "detail/window_state.hpp"
#include "qcore/host/window.hpp"
#include "qcore/security/process_hardening.hpp"
#include "scoped_temp_tree.hpp"

#ifdef _WIN32
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>
#endif

namespace qcore::host::detail {
namespace {

using areas_t = std::vector<work_area>;

// One 1920x1080 monitor, no taskbar offset.
const work_area kPrimary{0, 0, 1920, 1080};
// A second monitor to the right, same size.
const work_area kSecondary{1920, 0, 1920, 1080};

TEST(WindowGeometryClamp, InsideUnchanged) {
  const window_rect rect{100, 100, 800, 600};
  EXPECT_EQ(clamp_rect_to_work_area(rect, kPrimary).x, 100);
  EXPECT_EQ(clamp_rect_to_work_area(rect, kPrimary).y, 100);
  EXPECT_EQ(clamp_rect_to_work_area(rect, kPrimary).width, 800);
  EXPECT_EQ(clamp_rect_to_work_area(rect, kPrimary).height, 600);
}

TEST(WindowGeometryClamp, PartiallyOffRightAndBottomPulledIn) {
  const window_rect rect{1500, 900, 800, 600};
  const window_rect out = clamp_rect_to_work_area(rect, kPrimary);
  EXPECT_EQ(out.x, 1920 - 800);
  EXPECT_EQ(out.y, 1080 - 600);
  EXPECT_EQ(out.width, 800);
  EXPECT_EQ(out.height, 600);
}

TEST(WindowGeometryClamp, LargerThanAreaShrinksToArea) {
  const window_rect rect{-100, -50, 3000, 2000};
  const window_rect out = clamp_rect_to_work_area(rect, kPrimary);
  EXPECT_EQ(out.x, 0);
  EXPECT_EQ(out.y, 0);
  EXPECT_EQ(out.width, 1920);
  EXPECT_EQ(out.height, 1080);
}

TEST(WindowGeometryClamp, NegativeOriginPulledIn) {
  const window_rect rect{-200, -100, 800, 600};
  const window_rect out = clamp_rect_to_work_area(rect, kPrimary);
  EXPECT_EQ(out.x, 0);
  EXPECT_EQ(out.y, 0);
  EXPECT_EQ(out.width, 800);
  EXPECT_EQ(out.height, 600);
}

TEST(WindowGeometryClamp, OffsetWorkArea) {
  // A monitor whose work area starts at (1920, 40) (secondary monitor
  // with a top taskbar): clamping is relative to the area, not the
  // virtual-screen origin.
  const work_area area{1920, 40, 1920, 1040};
  const window_rect rect{3800, 1000, 800, 600};
  const window_rect out = clamp_rect_to_work_area(rect, area);
  EXPECT_EQ(out.x, 1920 + 1920 - 800);
  EXPECT_EQ(out.y, 40 + 1040 - 600);
  EXPECT_EQ(out.width, 800);
  EXPECT_EQ(out.height, 600);
}

TEST(WindowGeometryCenter, DefaultSizeInFullHd) {
  const window_rect out = center_rect_in_work_area(1280, 800, kPrimary);
  EXPECT_EQ(out.x, 320);
  EXPECT_EQ(out.y, 140);
  EXPECT_EQ(out.width, 1280);
  EXPECT_EQ(out.height, 800);
}

TEST(WindowGeometryCenter, OddDifferenceRoundsDown) {
  // (1920-1281)/2 = 319 (integer division), (1080-801)/2 = 139.
  const window_rect out = center_rect_in_work_area(1281, 801, kPrimary);
  EXPECT_EQ(out.x, 319);
  EXPECT_EQ(out.y, 139);
  EXPECT_EQ(out.width, 1281);
  EXPECT_EQ(out.height, 801);
}

TEST(WindowGeometryCenter, LargerThanAreaClampsToArea) {
  // Small laptop / 125% scaling: a 1280x800 window on a 1024x600 work
  // area opens filling the area, not off-screen.
  const work_area narrow_area{0, 0, 1024, 600};
  const window_rect out = center_rect_in_work_area(1280, 800, narrow_area);
  EXPECT_EQ(out.x, 0);
  EXPECT_EQ(out.y, 0);
  EXPECT_EQ(out.width, 1024);
  EXPECT_EQ(out.height, 600);
}

TEST(WindowGeometryCenter, OffsetWorkArea) {
  const window_rect out = center_rect_in_work_area(1280, 800, kSecondary);
  EXPECT_EQ(out.x, 1920 + 320);
  EXPECT_EQ(out.y, 140);
  EXPECT_EQ(out.width, 1280);
  EXPECT_EQ(out.height, 800);
}

TEST(WindowGeometryVisibility, FullyInsideIsVisible) {
  EXPECT_TRUE(is_rect_visible_on_any_monitor(window_rect{100, 100, 800, 600},
                                             areas_t{kPrimary}));
}

TEST(WindowGeometryVisibility, OnePixelSliverIsNotVisible) {
  // Only 1px of the rect is on the monitor: below the 100px threshold.
  EXPECT_FALSE(is_rect_visible_on_any_monitor(
      window_rect{1919, 100, 800, 600}, areas_t{kPrimary}));
}

TEST(WindowGeometryVisibility, ExactlyAtThresholdIsVisible) {
  // Exactly 100x100 visible: meets kMinVisibleIntersection.
  EXPECT_TRUE(is_rect_visible_on_any_monitor(window_rect{1820, 100, 800, 600},
                                             areas_t{kPrimary}));
}

TEST(WindowGeometryVisibility, BelowThresholdOnOneAxisIsNotVisible) {
  // 100px wide but only 99px tall on the monitor.
  EXPECT_FALSE(is_rect_visible_on_any_monitor(
      window_rect{1820, 981, 800, 600}, areas_t{kPrimary}));
}

TEST(WindowGeometryVisibility, DisjointIsNotVisible) {
  EXPECT_FALSE(is_rect_visible_on_any_monitor(
      window_rect{3000, 100, 800, 600}, areas_t{kPrimary}));
}

TEST(WindowGeometryVisibility, OnSecondMonitorIsVisible) {
  EXPECT_TRUE(is_rect_visible_on_any_monitor(
      window_rect{2000, 100, 800, 600}, areas_t{kPrimary, kSecondary}));
}

TEST(WindowGeometryVisibility, NoMonitorsIsNotVisible) {
  EXPECT_FALSE(
      is_rect_visible_on_any_monitor(window_rect{100, 100, 800, 600}, {}));
}

TEST(WindowGeometryPlacement, BottomTaskbarNoOffset) {
  // Primary monitor, taskbar at the bottom: rcWork == rcMonitor on
  // the top/left, so workspace == screen coordinates.
  const window_rect monitor{0, 0, 1920, 1080};
  const work_area area{0, 0, 1920, 1040};
  const window_rect out = placement_to_screen_rect(
      window_rect{100, 100, 900, 700}, monitor, area);
  EXPECT_EQ(out.x, 100);
  EXPECT_EQ(out.y, 100);
  EXPECT_EQ(out.width, 900);
  EXPECT_EQ(out.height, 700);
}

TEST(WindowGeometryPlacement, TopTaskbarShiftsDown) {
  // Primary monitor, 40px top taskbar: workspace y is 40 less than
  // screen y — the conversion adds the offset back, so the window
  // does not drift upward on restore.
  const window_rect monitor{0, 0, 1920, 1080};
  const work_area area{0, 40, 1920, 1040};
  const window_rect out = placement_to_screen_rect(
      window_rect{100, 60, 900, 660}, monitor, area);
  EXPECT_EQ(out.x, 100);
  EXPECT_EQ(out.y, 100);
  EXPECT_EQ(out.width, 900);
  EXPECT_EQ(out.height, 660);
}

TEST(WindowGeometryPlacement, LeftTaskbarShiftsRight) {
  const window_rect monitor{0, 0, 1920, 1080};
  const work_area area{60, 0, 1860, 1080};
  const window_rect out = placement_to_screen_rect(
      window_rect{40, 100, 840, 700}, monitor, area);
  EXPECT_EQ(out.x, 100);
  EXPECT_EQ(out.y, 100);
  EXPECT_EQ(out.width, 840);
  EXPECT_EQ(out.height, 700);
}

TEST(WindowGeometryPlacement, SecondaryMonitorNoTaskbar) {
  const window_rect monitor{1920, 0, 1920, 1080};
  const work_area area{1920, 0, 1920, 1080};
  const window_rect out = placement_to_screen_rect(
      window_rect{2000, 100, 800, 600}, monitor, area);
  EXPECT_EQ(out.x, 2000);
  EXPECT_EQ(out.y, 100);
}

TEST(WindowGeometryPlacement, SecondaryMonitorTopTaskbar) {
  const window_rect monitor{1920, 0, 1920, 1080};
  const work_area area{1920, 40, 1920, 1040};
  const window_rect out = placement_to_screen_rect(
      window_rect{2000, 60, 800, 600}, monitor, area);
  EXPECT_EQ(out.x, 2000);
  EXPECT_EQ(out.y, 100);
}

TEST(WindowGeometryResolve, SavedValidIsKept) {
  const window_rect saved{100, 100, 1280, 800};
  const initial_rect out = resolve_initial_rect(
      saved, false, areas_t{kPrimary}, window_rect{0, 0, 1280, 800});
  EXPECT_EQ(out.rect.x, 100);
  EXPECT_EQ(out.rect.y, 100);
  EXPECT_EQ(out.rect.width, 1280);
  EXPECT_EQ(out.rect.height, 800);
  EXPECT_FALSE(out.maximized);
}

TEST(WindowGeometryResolve, SavedMaximizedKeepsFlag) {
  const initial_rect out = resolve_initial_rect(
      window_rect{100, 100, 1280, 800}, true, areas_t{kPrimary},
      window_rect{0, 0, 1280, 800});
  EXPECT_TRUE(out.maximized);
  EXPECT_EQ(out.rect.x, 100);
  EXPECT_EQ(out.rect.y, 100);
}

TEST(WindowGeometryResolve, SavedPartiallyOffScreenIsClamped) {
  const initial_rect out = resolve_initial_rect(
      window_rect{1500, 900, 1280, 800}, false, areas_t{kPrimary},
      window_rect{0, 0, 1280, 800});
  EXPECT_EQ(out.rect.x, 1920 - 1280);
  EXPECT_EQ(out.rect.y, 1080 - 800);
  EXPECT_FALSE(out.maximized);
}

TEST(WindowGeometryResolve, SavedOnDisconnectedMonitorFallsBack) {
  // The saved rect is on the (now disconnected) second monitor only.
  const initial_rect out = resolve_initial_rect(
      window_rect{2000, 100, 1280, 800}, true, areas_t{kPrimary},
      window_rect{0, 0, 1280, 800});
  EXPECT_EQ(out.rect.x, 320);
  EXPECT_EQ(out.rect.y, 140);
  EXPECT_EQ(out.rect.width, 1280);
  EXPECT_EQ(out.rect.height, 800);
  EXPECT_FALSE(out.maximized);  // The fallback is never maximized.
}

TEST(WindowGeometryResolve, NoSavedStateCentersDefault) {
  const initial_rect out = resolve_initial_rect(
      std::nullopt, false, areas_t{kPrimary}, window_rect{0, 0, 1280, 800});
  EXPECT_EQ(out.rect.x, 320);
  EXPECT_EQ(out.rect.y, 140);
  EXPECT_EQ(out.rect.width, 1280);
  EXPECT_EQ(out.rect.height, 800);
  EXPECT_FALSE(out.maximized);
}

TEST(WindowGeometryResolve, EmptyAreasReturnsDefaultUnclamped) {
  const initial_rect out = resolve_initial_rect(
      window_rect{100, 100, 1280, 800}, false, {}, window_rect{0, 0, 1280, 800});
  EXPECT_EQ(out.rect.x, 0);
  EXPECT_EQ(out.rect.y, 0);
  EXPECT_FALSE(out.maximized);
}

TEST(WindowStateSerialize, CanonicalForm) {
  EXPECT_EQ(serialize_window_state(window_state{100, 120, 1280, 800, false}),
            "{\"v\":1,\"x\":100,\"y\":120,\"width\":1280,\"height\":800,"
            "\"maximized\":false}");
  EXPECT_EQ(serialize_window_state(window_state{-50, 0, 960, 600, true}),
            "{\"v\":1,\"x\":-50,\"y\":0,\"width\":960,\"height\":600,"
            "\"maximized\":true}");
}

TEST(WindowStateParse, RoundTrip) {
  const std::string text =
      serialize_window_state(window_state{100, 120, 1280, 800, true});
  const std::optional<window_state> parsed = parse_window_state(text);
  ASSERT_TRUE(parsed.has_value());
  // NOTE (run #33): clang-tidy's bugprone-unchecked-optional-access
  // does not model ASSERT_TRUE as a guard, so this explicit check is
  // what proves the .value() below safe — the original `parsed->...`
  // accesses were flagged 5 times in this test alone.
  if (!parsed.has_value()) {
    FAIL();
    return;
  }
  const auto& state = parsed.value();
  EXPECT_EQ(state.x, 100);
  EXPECT_EQ(state.y, 120);
  EXPECT_EQ(state.width, 1280);
  EXPECT_EQ(state.height, 800);
  EXPECT_TRUE(state.maximized);
}

TEST(WindowStateParse, AcceptsReorderedKeysAndWhitespace) {
  const std::optional<window_state> parsed = parse_window_state(
      "{\n  \"maximized\" : false, \"height\" : 600,\n"
      "  \"width\" : 960, \"y\" : 0, \"x\" : -50, \"v\" : 1 }");
  ASSERT_TRUE(parsed.has_value());
  // NOTE (run #33): same explicit guard as RoundTrip — ASSERT_TRUE
  // alone does not satisfy bugprone-unchecked-optional-access.
  if (!parsed.has_value()) {
    FAIL();
    return;
  }
  const auto& state = parsed.value();
  EXPECT_EQ(state.x, -50);
  EXPECT_EQ(state.width, 960);
  EXPECT_FALSE(state.maximized);
}

TEST(WindowStateParse, RejectsMissingKey) {
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"y\":120,\"width\":1280,\"height\":800}"));
}

TEST(WindowStateParse, RejectsUnknownKey) {
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"y\":120,\"width\":1280,\"height\":800,"
      "\"maximized\":false,\"dpi\":96}"));
}

TEST(WindowStateParse, RejectsDuplicateKey) {
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"x\":200,\"y\":120,\"width\":1280,"
      "\"height\":800,\"maximized\":false}"));
}

TEST(WindowStateParse, RejectsWrongVersion) {
  EXPECT_FALSE(parse_window_state(
      "{\"v\":2,\"x\":100,\"y\":120,\"width\":1280,\"height\":800,"
      "\"maximized\":false}"));
}

TEST(WindowStateParse, RejectsTrailingData) {
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"y\":120,\"width\":1280,\"height\":800,"
      "\"maximized\":false} extra"));
}

TEST(WindowStateParse, RejectsZeroAndNegativeSizes) {
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"y\":120,\"width\":0,\"height\":800,"
      "\"maximized\":false}"));
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"y\":120,\"width\":1280,\"height\":-5,"
      "\"maximized\":false}"));
}

TEST(WindowStateParse, RejectsOutOfRangeCoordinates) {
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":20000,\"y\":120,\"width\":1280,\"height\":800,"
      "\"maximized\":false}"));
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"y\":120,\"width\":20000,\"height\":800,"
      "\"maximized\":false}"));
}

TEST(WindowStateParse, RejectsWrongTypes) {
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":\"100\",\"y\":120,\"width\":1280,\"height\":800,"
      "\"maximized\":false}"));
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"y\":120,\"width\":1280,\"height\":800,"
      "\"maximized\":\"false\"}"));
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1.5,\"x\":100,\"y\":120,\"width\":1280,\"height\":800,"
      "\"maximized\":false}"));
}

TEST(WindowStateParse, RejectsEmptyAndGarbage) {
  EXPECT_FALSE(parse_window_state(""));
  EXPECT_FALSE(parse_window_state("not json"));
  EXPECT_FALSE(parse_window_state("{}"));
  EXPECT_FALSE(parse_window_state(
      "{\"v\":1,\"x\":100,\"y\":120,\"width\":1280,\"height\":800,"));
}


// ---------------------------------------------------------------------------
// REG-198: the state-directory decisions and the save's missing-parent result.
// No window is created: classify/provision are pure std::filesystem, and
// write_window_state_file is a free function of a path and plain state.
// ---------------------------------------------------------------------------

namespace fs = std::filesystem;

// A directory under the system temp path, removed on scope exit. The removal
// goes through qcore::testing::remove_tree, which catches everything, as a
// cleanup path must.
class state_dir_sandbox {
 public:
  state_dir_sandbox() {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    root_ = fs::temp_directory_path() /
            (std::string("qcore_state_dir_") + info->test_suite_name() + "_" +
             info->name() + "_" +
             std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
    std::error_code ec;
    fs::remove_all(root_, ec);
    fs::create_directories(root_, ec);
  }
  state_dir_sandbox(const state_dir_sandbox&) = delete;
  state_dir_sandbox& operator=(const state_dir_sandbox&) = delete;
  state_dir_sandbox(state_dir_sandbox&&) = delete;
  state_dir_sandbox& operator=(state_dir_sandbox&&) = delete;
  ~state_dir_sandbox() noexcept {
    static_cast<void>(qcore::testing::remove_tree(root_));
  }
  const fs::path& root() const { return root_; }

 private:
  fs::path root_;
};

window::state_to_save valid_state() {
  window::state_to_save state;
  state.x = 10;
  state.y = 20;
  state.width = 800;
  state.height = 600;
  state.maximized = false;
  state.valid = true;
  return state;
}

// Makes a directory junction at `link` pointing at `target`: no privilege
// needed, unlike a directory symlink. The tests ASSERT on the result, so a
// runner that cannot make one fails loudly instead of passing silently. The
// command is run the way qcore-security's own junction fixture does it
// (cmd.exe by absolute path, bounded wait, exit code checked), and the result
// is confirmed by reading the reparse attribute back.
bool make_junction(const fs::path& link, const fs::path& target) {
#ifdef _WIN32
  wchar_t system_directory[MAX_PATH];
  const UINT length = ::GetSystemDirectoryW(system_directory, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return false;
  }
  const std::wstring cmd_exe =
      std::wstring(system_directory, length) + L"\\cmd.exe";
  std::wstring command_line = L"\"" + cmd_exe + L"\" /c mklink /J \"" +
                              link.native() + L"\" \"" + target.native() +
                              L"\"";
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (::CreateProcessW(cmd_exe.c_str(), command_line.data(), nullptr, nullptr,
                       FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                       &process) == FALSE) {
    return false;
  }
  constexpr DWORD kWaitMilliseconds = 10000;
  DWORD exit_code = 1;
  const bool finished =
      ::WaitForSingleObject(process.hProcess, kWaitMilliseconds) ==
          WAIT_OBJECT_0 &&
      ::GetExitCodeProcess(process.hProcess, &exit_code) != FALSE;
  ::CloseHandle(process.hThread);
  ::CloseHandle(process.hProcess);
  if (!finished || exit_code != 0) {
    return false;
  }
  const DWORD attributes = ::GetFileAttributesW(link.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
  static_cast<void>(link);
  static_cast<void>(target);
  return false;
#endif
}

TEST(StateDirectoryClassify, MapsOneComponentToDistinctResults) {
  using fs_type = fs::file_type;
  EXPECT_EQ(classify_component(fs::file_status(fs_type::directory), {}, false)
                .status,
            state_directory_status::present);
  EXPECT_EQ(classify_component(fs::file_status(fs_type::not_found), {}, false)
                .status,
            state_directory_status::missing);
  EXPECT_EQ(classify_component(fs::file_status(fs_type::regular), {}, false)
                .status,
            state_directory_status::not_a_directory);
  // A reparse point is rejected even when it presents as a directory.
  EXPECT_EQ(classify_component(fs::file_status(fs_type::directory), {}, true)
                .status,
            state_directory_status::reparse_point);
  EXPECT_EQ(classify_component(fs::file_status(fs_type::symlink), {}, false)
                .status,
            state_directory_status::reparse_point);
  const std::error_code denied =
      std::make_error_code(std::errc::permission_denied);
  const state_directory_result failed =
      classify_component(fs::file_status(fs_type::none), denied, false);
  EXPECT_EQ(failed.status, state_directory_status::query_failed);
  EXPECT_EQ(failed.code, denied.value());
}

TEST(StateDirectoryClassify, ReadsTheRealFilesystem) {
  const state_dir_sandbox sandbox;
  EXPECT_EQ(classify_state_directory(sandbox.root()).status,
            state_directory_status::present);
  EXPECT_EQ(classify_state_directory(sandbox.root() / "absent").status,
            state_directory_status::missing);
  EXPECT_EQ(classify_state_directory(sandbox.root() / "absent" / "deeper")
                .status,
            state_directory_status::missing);
  const fs::path file = sandbox.root() / "a_file";
  std::ofstream(file) << "x";
  EXPECT_EQ(classify_state_directory(file).status,
            state_directory_status::not_a_directory);
}

TEST(StateDirectoryClassify, RejectsAJunctionAsTheDirectoryAndAsAnAncestor) {
  const state_dir_sandbox sandbox;
  const fs::path real = sandbox.root() / "real";
  fs::create_directories(real / "child");
  const fs::path link = sandbox.root() / "link";
  ASSERT_TRUE(make_junction(link, real))
      << "the junction fixture could not be created";
  EXPECT_EQ(classify_state_directory(link).status,
            state_directory_status::reparse_point);
  EXPECT_EQ(classify_state_directory(link / "child").status,
            state_directory_status::reparse_point);
  EXPECT_EQ(classify_state_directory(real).status,
            state_directory_status::present);
}

TEST(StateDirectoryProvision, SecuresADirectoryItMadeAndMovesItIntoPlace) {
  const state_dir_sandbox sandbox;
  const fs::path target = sandbox.root() / "a" / "b";
  int calls = 0;
  fs::path secured;
  const provision_result result = provision_state_directory(
      target,
      [&](const fs::path& directory) {
        ++calls;
        secured = directory;
        // The final path must not exist while the securer runs.
        EXPECT_FALSE(fs::exists(target));
        return qcore::result<void>::ok();
      },
      "t1");
  EXPECT_EQ(result.outcome, provision_outcome::created_and_secured);
  EXPECT_EQ(calls, 1);
  EXPECT_NE(secured, target);
  EXPECT_TRUE(fs::is_directory(target));
  EXPECT_FALSE(fs::exists(secured));
}

TEST(StateDirectoryProvision, NeverPassesAnExistingDirectoryToTheSecurer) {
  const state_dir_sandbox sandbox;
  const fs::path existing = sandbox.root() / "existing";
  fs::create_directories(existing / "profile" / "nested");
  std::ofstream(existing / "profile" / "nested" / "data") << "keep";
  int calls = 0;
  const provision_result result = provision_state_directory(
      existing,
      [&](const fs::path&) {
        ++calls;
        return qcore::result<void>::ok();
      },
      "t1");
  EXPECT_EQ(result.outcome, provision_outcome::already_present);
  EXPECT_EQ(calls, 0);
  EXPECT_TRUE(fs::exists(existing / "profile" / "nested" / "data"));
}

TEST(StateDirectoryProvision, SecureFailureLeavesNothingAtTheFinalPath) {
  const state_dir_sandbox sandbox;
  const fs::path target = sandbox.root() / "state";
  const provision_result failed = provision_state_directory(
      target,
      [](const fs::path&) {
        return qcore::result<void>::err(
            qcore::make_error(1234, "refused", "test"));
      },
      "t1");
  EXPECT_EQ(failed.outcome, provision_outcome::secure_failed);
  EXPECT_EQ(failed.code, 1234);
  EXPECT_FALSE(failed.temporary_left);
  EXPECT_FALSE(fs::exists(target));
  // Nothing of the attempt is left beside it either.
  EXPECT_TRUE(fs::is_empty(sandbox.root()));

  // The next attempt is not poisoned by the failed one: it sees a missing
  // directory, secures a fresh one, and moves it into place.
  int calls = 0;
  const provision_result retried = provision_state_directory(
      target,
      [&](const fs::path&) {
        ++calls;
        return qcore::result<void>::ok();
      },
      "t2");
  EXPECT_EQ(retried.outcome, provision_outcome::created_and_secured);
  EXPECT_EQ(calls, 1);
  EXPECT_TRUE(fs::is_directory(target));
}

TEST(StateDirectoryProvision, FailedRollbackStillLeavesTheFinalPathAbsent) {
  const state_dir_sandbox sandbox;
  const fs::path target = sandbox.root() / "state";
  // The securer fails after something landed in the temporary directory, so
  // the non-recursive remove cannot remove it: it is reported, not deleted
  // recursively.
  const provision_result failed = provision_state_directory(
      target,
      [](const fs::path& directory) {
        std::ofstream(directory / "stray") << "x";
        return qcore::result<void>::err(
            qcore::make_error(1234, "refused", "test"));
      },
      "t1");
  EXPECT_EQ(failed.outcome, provision_outcome::secure_failed);
  EXPECT_TRUE(failed.temporary_left);
  EXPECT_FALSE(fs::exists(target));
  EXPECT_TRUE(fs::exists(fs::path(target).concat(".provisioning-t1") / "stray"));

  // The leftover is not trusted state: the next run still sees a missing
  // directory and provisions a fresh one under a new name.
  const provision_result retried = provision_state_directory(
      target, [](const fs::path&) { return qcore::result<void>::ok(); }, "t2");
  EXPECT_EQ(retried.outcome, provision_outcome::created_and_secured);
  EXPECT_TRUE(fs::is_directory(target));
}

TEST(StateDirectoryProvision, RefusesABlockingFile) {
  const state_dir_sandbox sandbox;
  int calls = 0;
  const auto count = [&](const fs::path&) {
    ++calls;
    return qcore::result<void>::ok();
  };
  const fs::path file = sandbox.root() / "a_file";
  std::ofstream(file) << "x";
  EXPECT_EQ(provision_state_directory(file, count, "t1").outcome,
            provision_outcome::blocked);
  EXPECT_EQ(provision_state_directory(file / "child", count, "t1").outcome,
            provision_outcome::blocked);
  EXPECT_EQ(calls, 0);
  EXPECT_TRUE(fs::is_regular_file(file));
}

TEST(StateDirectoryProvision, RefusesAJunction) {
  const state_dir_sandbox sandbox;
  const fs::path real = sandbox.root() / "real";
  fs::create_directories(real);
  const fs::path link = sandbox.root() / "link";
  ASSERT_TRUE(make_junction(link, real))
      << "the junction fixture could not be created";
  int calls = 0;
  const auto count = [&](const fs::path&) {
    ++calls;
    return qcore::result<void>::ok();
  };
  EXPECT_EQ(provision_state_directory(link, count, "t1").outcome,
            provision_outcome::rejected_reparse_point);
  EXPECT_EQ(provision_state_directory(link / "sub", count, "t1").outcome,
            provision_outcome::rejected_reparse_point);
  EXPECT_FALSE(fs::exists(real / "sub"));
  EXPECT_EQ(calls, 0);
}

// Publication must never replace what is already at the final path. The
// injected securer runs before publication, so it can plant a destination the
// way a concurrent process could. The staged directory carries a marker so a
// replacement would be visible in the destination.
TEST(StateDirectoryProvision, PublicationDoesNotReplaceAnEmptyDestination) {
  const state_dir_sandbox sandbox;
  const fs::path target = sandbox.root() / "state";
  const provision_result result = provision_state_directory(
      target,
      [&](const fs::path& staging) {
        std::ofstream(staging / "staged_marker") << "staged";
        fs::create_directory(target);  // appears before publication
        return qcore::result<void>::ok();
      },
      "t1");
  EXPECT_EQ(result.outcome, provision_outcome::already_present);
  EXPECT_TRUE(fs::is_directory(target));
  EXPECT_TRUE(fs::is_empty(target));  // nothing from the staged directory
  // The staged directory held a marker, so the non-recursive remove could not
  // remove it: reported, left alone, never trusted.
  EXPECT_TRUE(result.temporary_left);
}

TEST(StateDirectoryProvision, PublicationDoesNotReplaceADestinationWithAMarker) {
  const state_dir_sandbox sandbox;
  const fs::path target = sandbox.root() / "state";
  const provision_result result = provision_state_directory(
      target,
      [&](const fs::path& staging) {
        std::ofstream(staging / "staged_marker") << "staged";
        fs::create_directory(target);
        std::ofstream(target / "theirs") << "theirs";
        return qcore::result<void>::ok();
      },
      "t1");
  EXPECT_EQ(result.outcome, provision_outcome::already_present);
  EXPECT_TRUE(fs::exists(target / "theirs"));
  EXPECT_FALSE(fs::exists(target / "staged_marker"));
}

#ifdef _WIN32
// The directory must carry the protected DACL at its FINAL path after
// publication: the DACL is set on the staging name and has to survive the
// move. Real secure_data_directory, no injected securer.
std::wstring sid_text(PSID sid) {
  LPWSTR text = nullptr;
  std::wstring out;
  if (::ConvertSidToStringSidW(sid, &text) != 0 && text != nullptr) {
    out = text;
    ::LocalFree(text);
  }
  return out;
}

std::wstring current_user_sid_text() {
  HANDLE token = nullptr;
  std::wstring out;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) != 0) {
    DWORD size = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buffer(size);
    if (size != 0 &&
        ::GetTokenInformation(token, TokenUser, buffer.data(), size, &size) !=
            0) {
      out = sid_text(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid);
    }
    ::CloseHandle(token);
  }
  return out;
}

TEST(StateDirectoryProvision, FinalPathCarriesTheProtectedDaclAfterPublication) {
  const state_dir_sandbox sandbox;
  const fs::path target = sandbox.root() / "state";
  const provision_result result = provision_state_directory(
      target,
      [](const fs::path& directory) {
        return qcore::security::secure_data_directory(directory);
      },
      "t1");
  ASSERT_EQ(result.outcome, provision_outcome::created_and_secured);
  ASSERT_TRUE(fs::is_directory(target));

  PACL dacl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  const DWORD status = ::GetNamedSecurityInfoW(
      target.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
      nullptr, &dacl, nullptr, &descriptor);
  // The descriptor is released on every way out of this test, including the
  // FAIL()s below, so an early return cannot leak it.
  detail_policy::local_free_guard descriptor_guard;
  descriptor_guard.pointer = descriptor;
  // Each out-pointer is checked with plain control flow before it is used:
  // the analysis pass does not follow an ASSERT-only guard, so a null DACL
  // would be reported as a dereference rather than as a failed test.
  if (status != static_cast<DWORD>(ERROR_SUCCESS)) {
    FAIL() << "GetNamedSecurityInfoW failed with error " << status;
  }
  if (descriptor == nullptr) {
    FAIL() << "the final path has no security descriptor";
  }
  if (dacl == nullptr) {
    FAIL() << "the final path has no DACL";
  }
  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  if (::GetSecurityDescriptorControl(descriptor, &control, &revision) == 0) {
    FAIL() << "GetSecurityDescriptorControl failed";
  }
  EXPECT_NE(control & SE_DACL_PROTECTED, 0);

  const std::wstring user = current_user_sid_text();
  ASSERT_FALSE(user.empty());
  const std::vector<std::wstring> allowed = {user, L"S-1-5-18",
                                             L"S-1-5-32-544"};
  bool saw_user = false;
  for (DWORD i = 0; i < dacl->AceCount; ++i) {
    void* ace = nullptr;
    if (::GetAce(dacl, i, &ace) == 0 || ace == nullptr) {
      FAIL() << "GetAce returned no ACE for index " << i;
    }
    const auto* header = static_cast<ACE_HEADER*>(ace);
    EXPECT_EQ(header->AceType, ACCESS_ALLOWED_ACE_TYPE);
    const auto* allow = static_cast<ACCESS_ALLOWED_ACE*>(ace);
    const std::wstring trustee =
        sid_text(reinterpret_cast<PSID>(const_cast<DWORD*>(&allow->SidStart)));
    EXPECT_NE(std::find(allowed.begin(), allowed.end(), trustee),
              allowed.end())
        << "unexpected trustee in the DACL";
    EXPECT_EQ(allow->Mask & FILE_ALL_ACCESS,
              static_cast<DWORD>(FILE_ALL_ACCESS));
    EXPECT_NE(header->AceFlags & OBJECT_INHERIT_ACE, 0);
    EXPECT_NE(header->AceFlags & CONTAINER_INHERIT_ACE, 0);
    saw_user = saw_user || trustee == user;
  }
  EXPECT_TRUE(saw_user);
}

// The owner and DACL of `path` as one string, so a test can prove that a
// check changed nothing.
std::wstring security_text(const fs::path& path) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (::GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
                              OWNER_SECURITY_INFORMATION |
                                  DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, nullptr, nullptr,
                              &descriptor) != ERROR_SUCCESS) {
    return L"<unreadable>";
  }
  LPWSTR text = nullptr;
  std::wstring out;
  if (::ConvertSecurityDescriptorToStringSecurityDescriptorW(
          descriptor, SDDL_REVISION_1,
          OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &text,
          nullptr) != 0 &&
      text != nullptr) {
    out = text;
    ::LocalFree(text);
  }
  ::LocalFree(descriptor);
  return out;
}

// A directory made the plain way inherits its DACL from the temp folder: it is
// not protected, so the check must call it weak.
TEST(StateDirectoryPolicy, AnInheritedUnprotectedDirectoryIsWeak) {
  const state_dir_sandbox sandbox;
  const fs::path dir = sandbox.root() / "weak";
  ASSERT_TRUE(fs::create_directory(dir));
  EXPECT_EQ(check_existing_state_directory(dir),
            directory_policy_verdict::weak);
}

// A directory hardened by secure_data_directory is the private policy.
TEST(StateDirectoryPolicy, AHardenedDirectoryIsVerifiedPrivate) {
  const state_dir_sandbox sandbox;
  const fs::path dir = sandbox.root() / "hardened";
  ASSERT_TRUE(fs::create_directory(dir));
  ASSERT_TRUE(qcore::security::secure_data_directory(dir).has_value());
  EXPECT_EQ(check_existing_state_directory(dir),
            directory_policy_verdict::verified_private);
}

// The check only reads: owner and DACL are identical afterwards, for both a
// weak and a hardened directory, and no child is touched.
TEST(StateDirectoryPolicy, TheCheckChangesNothing) {
  const state_dir_sandbox sandbox;
  const fs::path weak = sandbox.root() / "weak";
  const fs::path hardened = sandbox.root() / "hardened";
  ASSERT_TRUE(fs::create_directory(weak));
  ASSERT_TRUE(fs::create_directory(hardened));
  ASSERT_TRUE(qcore::security::secure_data_directory(hardened).has_value());
  std::ofstream(weak / "child") << "x";
  const std::wstring weak_before = security_text(weak);
  const std::wstring child_before = security_text(weak / "child");
  const std::wstring hardened_before = security_text(hardened);
  ASSERT_NE(weak_before, L"<unreadable>");
  static_cast<void>(check_existing_state_directory(weak));
  static_cast<void>(check_existing_state_directory(hardened));
  EXPECT_EQ(security_text(weak), weak_before);
  EXPECT_EQ(security_text(weak / "child"), child_before);
  EXPECT_EQ(security_text(hardened), hardened_before);
}

// Not a directory, or missing: nothing to verify.
TEST(StateDirectoryPolicy, AMissingPathIsNotVerified) {
  const state_dir_sandbox sandbox;
  EXPECT_EQ(check_existing_state_directory(sandbox.root() / "absent"),
            directory_policy_verdict::not_verified);
}
#endif  // _WIN32

// The decision, from facts alone: runs on any host. The private shape is the
// one secure_data_directory writes.
policy_facts private_policy() {
  policy_facts facts;
  facts.query_ok = true;
  facts.dacl_present = true;
  facts.dacl_protected = true;
  facts.owner_trusted = true;
  for (const bool user : {true, false}) {
    ace_facts ace;
    ace.allow = true;
    ace.trusted_trustee = true;
    ace.user_trustee = user;
    ace.mask = kPolicyFullAccessMask;
    ace.flags = static_cast<std::uint8_t>(kPolicyObjectInherit |
                                          kPolicyContainerInherit);
    facts.aces.push_back(ace);
  }
  return facts;
}

TEST(StateDirectoryPolicyDecision, AcceptsThePrivatePolicy) {
  EXPECT_EQ(evaluate_directory_policy(private_policy()),
            directory_policy_verdict::verified_private);
}

TEST(StateDirectoryPolicyDecision, RejectsANullUnprotectedOrForeignOwnedDacl) {
  policy_facts null_dacl = private_policy();
  null_dacl.dacl_present = false;
  null_dacl.aces.clear();
  EXPECT_EQ(evaluate_directory_policy(null_dacl),
            directory_policy_verdict::weak);
  policy_facts unprotected = private_policy();
  unprotected.dacl_protected = false;
  EXPECT_EQ(evaluate_directory_policy(unprotected),
            directory_policy_verdict::weak);
  policy_facts foreign_owner = private_policy();
  foreign_owner.owner_trusted = false;
  EXPECT_EQ(evaluate_directory_policy(foreign_owner),
            directory_policy_verdict::weak);
}

TEST(StateDirectoryPolicyDecision, RejectsAnyOtherTrusteeOrAceType) {
  policy_facts other_trustee = private_policy();
  ace_facts everyone;
  everyone.allow = true;
  everyone.trusted_trustee = false;
  everyone.mask = kPolicyFullAccessMask;
  other_trustee.aces.push_back(everyone);
  EXPECT_EQ(evaluate_directory_policy(other_trustee),
            directory_policy_verdict::weak);
  policy_facts other_type = private_policy();
  ace_facts denied;
  denied.allow = false;
  denied.trusted_trustee = true;
  other_type.aces.push_back(denied);
  EXPECT_EQ(evaluate_directory_policy(other_type),
            directory_policy_verdict::weak);
}

TEST(StateDirectoryPolicyDecision, RequiresFullInheritableAccessForTheUser) {
  policy_facts no_user = private_policy();
  no_user.aces.erase(no_user.aces.begin());  // the user's ACE is first
  EXPECT_EQ(evaluate_directory_policy(no_user),
            directory_policy_verdict::weak);
  policy_facts narrow_mask = private_policy();
  narrow_mask.aces[0].mask = 0x00120089U;  // read-only
  EXPECT_EQ(evaluate_directory_policy(narrow_mask),
            directory_policy_verdict::weak);
  policy_facts not_inheritable = private_policy();
  not_inheritable.aces[0].flags = kPolicyContainerInherit;
  EXPECT_EQ(evaluate_directory_policy(not_inheritable),
            directory_policy_verdict::weak);
}

TEST(StateDirectoryPolicyDecision, AFailedReadIsNotVerifiedNeverAccepted) {
  policy_facts failed = private_policy();
  failed.query_ok = false;
  EXPECT_EQ(evaluate_directory_policy(failed),
            directory_policy_verdict::not_verified);
  EXPECT_FALSE(persistence_allowed(false, directory_policy_verdict::not_verified));
  EXPECT_FALSE(persistence_allowed(false, directory_policy_verdict::weak));
  EXPECT_TRUE(persistence_allowed(false,
                                  directory_policy_verdict::verified_private));
}

TEST(StateDirectoryPolicyDecision, AnExplicitPathIsNeverCheckedOrDisabled) {
  EXPECT_FALSE(should_check_state_directory(true));
  EXPECT_TRUE(should_check_state_directory(false));
  // Whatever the verdict would have been, an explicit path keeps persistence:
  // its permissions are the embedder's policy.
  EXPECT_TRUE(persistence_allowed(true, directory_policy_verdict::weak));
  EXPECT_TRUE(persistence_allowed(true, directory_policy_verdict::not_verified));
}

// Queries the classification would issue for `path`, in order. A rejected
// path is reported as a single "REJECTED" entry. Pure text, so it runs on any
// host; it proves how paths are split, not what Win32 does with the result.
std::vector<std::wstring> planned_queries(const std::wstring& path) {
  std::vector<std::wstring> out;
  for (const std::wstring& prefix : path_prefixes(path)) {
    const component_plan plan = plan_component_text(prefix);
    if (plan.rejected) {
      out.emplace_back(L"REJECTED");
      return out;
    }
    if (plan.inspect) {
      out.push_back(plan.query);
    }
  }
  return out;
}

using queries_t = std::vector<std::wstring>;

TEST(StateDirectoryPlan, UncSkipsServerAndGivesOnlyTheShareRootASeparator) {
  EXPECT_EQ(planned_queries(LR"(\\server\share\dir\state)"),
            (queries_t{LR"(\\server\share\)", LR"(\\server\share\dir)",
                       LR"(\\server\share\dir\state)"}));
  // A state directory that is the share root itself.
  EXPECT_EQ(planned_queries(LR"(\\server\share)"),
            (queries_t{LR"(\\server\share\)"}));
}

TEST(StateDirectoryPlan, ExtendedUncIsSplitAfterTheUncSegment) {
  EXPECT_EQ(planned_queries(LR"(\\?\UNC\server\share\dir\state)"),
            (queries_t{LR"(\\?\UNC\server\share\)",
                       LR"(\\?\UNC\server\share\dir)",
                       LR"(\\?\UNC\server\share\dir\state)"}));
  // Case-insensitive "UNC", and the NT spelling.
  EXPECT_EQ(planned_queries(LR"(\\?\unc\server\share\dir)"),
            (queries_t{LR"(\\?\unc\server\share\)",
                       LR"(\\?\unc\server\share\dir)"}));
  EXPECT_EQ(planned_queries(LR"(\??\UNC\server\share\dir)"),
            (queries_t{LR"(\??\UNC\server\share\)",
                       LR"(\??\UNC\server\share\dir)"}));
}

TEST(StateDirectoryPlan, VerbatimDrivePathsGetNoTrailingSeparator) {
  // The regression this guards: "\\?\C:" is not a UNC server, and no level of
  // an ordinary directory may get a trailing separator (it would follow a
  // junction).
  EXPECT_EQ(planned_queries(LR"(\\?\C:\Users\x\state)"),
            (queries_t{LR"(\\?\C:\Users)", LR"(\\?\C:\Users\x)",
                       LR"(\\?\C:\Users\x\state)"}));
  EXPECT_EQ(planned_queries(LR"(\??\C:\Users\x)"),
            (queries_t{LR"(\??\C:\Users)", LR"(\??\C:\Users\x)"}));
}

TEST(StateDirectoryPlan, DrivePathsSkipOnlyTheBareDriveAndNeverGetASeparator) {
  EXPECT_EQ(planned_queries(LR"(C:\Users\x\state)"),
            (queries_t{LR"(C:\Users)", LR"(C:\Users\x)",
                       LR"(C:\Users\x\state)"}));
  EXPECT_EQ(planned_queries(L"C:/Users/x"),
            (queries_t{L"C:/Users", L"C:/Users/x"}));
  // A trailing separator on the input is not carried into the last query.
  EXPECT_EQ(planned_queries(LR"(C:\Users\x\)"),
            (queries_t{LR"(C:\Users)", LR"(C:\Users\x)"}));
}

TEST(StateDirectoryPlan, DeviceAndOtherVerbatimNamespacesAreRejected) {
  const queries_t rejected{L"REJECTED"};
  EXPECT_EQ(planned_queries(LR"(\\.\C:\state)"), rejected);
  EXPECT_EQ(planned_queries(LR"(\\.\pipe\state)"), rejected);
  EXPECT_EQ(planned_queries(LR"(\\?\Volume{01234567-89ab-cdef-0123-456789abcdef}\state)"),
            rejected);
  EXPECT_EQ(planned_queries(LR"(\\?\GLOBALROOT\Device\x\state)"), rejected);
  EXPECT_EQ(planned_queries(LR"(\\?\pipe\state)"), rejected);
}

#ifdef _WIN32
// What Win32 actually does with a rejected namespace: the real
// classification reports a failed query, not "present" and not "missing".
TEST(StateDirectoryPlan, ClassifyReportsAFailedQueryForTheDeviceNamespace) {
  const state_directory_result result =
      classify_state_directory(fs::path(LR"(\\.\C:\qcore-state)"));
  EXPECT_EQ(result.status, state_directory_status::query_failed);
}

// Native check that an extended-length drive path is classified like the same
// ordinary path, and that a junction below it is still rejected (no
// trailing-separator follow).
TEST(StateDirectoryPlan, ExtendedDrivePathClassifiesLikeTheOrdinaryOne) {
  const state_dir_sandbox sandbox;
  const fs::path dir = sandbox.root() / "state";
  fs::create_directory(dir);
  const fs::path extended = fs::path(L"\\\\?\\") / fs::absolute(dir);
  EXPECT_EQ(classify_state_directory(extended).status,
            state_directory_status::present);
  EXPECT_EQ(classify_state_directory(extended / "absent").status,
            state_directory_status::missing);
  const fs::path link = sandbox.root() / "link";
  ASSERT_TRUE(make_junction(link, dir))
      << "the junction fixture could not be created";
  EXPECT_EQ(classify_state_directory(fs::path(L"\\\\?\\") /
                                     fs::absolute(link)).status,
            state_directory_status::reparse_point);
}
#endif  // _WIN32

TEST(WindowStateSave, MissingParentReportsDirectoryMissingAndCreatesNothing) {
  const state_dir_sandbox sandbox;
  const fs::path parent = sandbox.root() / "not_made_yet";
  const window::state_write_result result =
      write_window_state_file(parent / "window_state.json", valid_state());
  EXPECT_EQ(result.outcome, window::state_write_outcome::directory_missing);
  EXPECT_FALSE(fs::exists(parent));
}

TEST(WindowStateSave, ParentThatIsAFileReportsNotADirectory) {
  const state_dir_sandbox sandbox;
  const fs::path file = sandbox.root() / "a_file";
  std::ofstream(file) << "x";
  const window::state_write_result result =
      write_window_state_file(file / "window_state.json", valid_state());
  EXPECT_EQ(result.outcome,
            window::state_write_outcome::directory_not_a_directory);
  EXPECT_TRUE(fs::is_regular_file(file));
}

TEST(WindowStateSave, JunctionParentIsRejectedAndNothingIsWrittenThroughIt) {
  const state_dir_sandbox sandbox;
  const fs::path real = sandbox.root() / "real";
  fs::create_directories(real);
  const fs::path link = sandbox.root() / "link";
  ASSERT_TRUE(make_junction(link, real))
      << "the junction fixture could not be created";
  const window::state_write_result result =
      write_window_state_file(link / "window_state.json", valid_state());
  EXPECT_EQ(result.outcome, window::state_write_outcome::directory_reparse_point);
  EXPECT_TRUE(fs::is_empty(real));
}

TEST(WindowStateSave, ExistingParentWritesTheFileAndLeavesNoTempFile) {
  const state_dir_sandbox sandbox;
  const fs::path target = sandbox.root() / "window_state.json";
  const window::state_write_result result =
      write_window_state_file(target, valid_state());
  EXPECT_EQ(result.outcome, window::state_write_outcome::written);
  EXPECT_TRUE(fs::is_regular_file(target));
  EXPECT_FALSE(fs::exists(fs::path(target).concat(".tmp")));
}

}  // namespace
}  // namespace qcore::host::detail
