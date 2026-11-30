// Tests for the Step 4 pure window geometry + state-file helpers
// (engine/qcore-host/src/detail/window_geometry.hpp,
// engine/qcore-host/src/detail/window_state.hpp). Pure logic only —
// no Win32, no I/O — so these run on any platform, including the
// Linux CI used for local verification.

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

#include "detail/window_geometry.hpp"
#include "detail/window_state.hpp"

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
  const work_area small{0, 0, 1024, 600};
  const window_rect out = center_rect_in_work_area(1280, 800, small);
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

}  // namespace
}  // namespace qcore::host::detail
