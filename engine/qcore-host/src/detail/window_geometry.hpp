// qcore::host::detail — pure window-geometry helpers (Phase 3, Step 4).
//
// No Win32 types, no I/O: every function here is a pure function over
// plain ints, so the whole unit is testable on any platform (see
// tests/test_host_window_geometry.cpp). All rects are in SCREEN
// coordinates (physical pixels — the same units MONITORINFO::rcWork
// uses). Sizes entering the resolve step are WINDOW rects (frame
// included): the caller converts client sizes with
// AdjustWindowRectExForDpi before calling in, and converts back only
// at the Win32 boundary.
//
// Coordinate rule (Step 4, note 1): WINDOWPLACEMENT::rcNormalPosition
// is in WORKSPACE coordinates, while GetWindowRect and
// MONITORINFO::rcWork are in screen coordinates. The conversion is the
// (rcWork - rcMonitor) offset of the window's monitor —
// placement_to_screen_rect() below — so a top or left taskbar never
// makes the restored window drift.
#pragma once

#include <algorithm>
#include <optional>
#include <vector>

namespace qcore::host::detail {

// A rectangle in screen coordinates (physical pixels).
struct window_rect {
  int x;
  int y;
  int width;
  int height;
};

// One monitor's work area (MONITORINFO::rcWork) in screen coordinates.
struct work_area {
  int x;
  int y;
  int width;
  int height;
};

// The outcome of the restore-or-default decision: where to create the
// window, and whether to show it maximized.
struct initial_rect {
  window_rect rect;
  bool maximized;
};

// Minimum visible intersection for a saved rect to count as "on a
// monitor" (Step 4 plan): a sliver of a few pixels is not a visible
// window. Both axes must meet it.
inline constexpr int kMinVisibleIntersection = 100;

// Pulls `rect` fully inside `area`; if it is larger than the area on
// an axis, it is shrunk to the area on that axis. Precondition:
// rect.width/height > 0 (the state parser and AdjustWindowRectExForDpi
// both guarantee positive sizes).
inline window_rect clamp_rect_to_work_area(window_rect rect,
                                           work_area area) {
  const int width = std::min(rect.width, area.width);
  const int height = std::min(rect.height, area.height);
  const int x = std::clamp(rect.x, area.x, area.x + area.width - width);
  const int y = std::clamp(rect.y, area.y, area.y + area.height - height);
  return window_rect{x, y, width, height};
}

// Centers a rect of `width` x `height` in `area`; if it is larger than
// the area on an axis, it is shrunk to the area on that axis (a
// 1280x800 window on a smaller work area — small laptop, 125%/150%
// scaling — still opens fully visible).
inline window_rect center_rect_in_work_area(int width, int height,
                                            work_area area) {
  const int w = std::min(width, area.width);
  const int h = std::min(height, area.height);
  const int x = area.x + (area.width - w) / 2;
  const int y = area.y + (area.height - h) / 2;
  return window_rect{x, y, w, h};
}

// True when `rect` intersects `area` by at least `min_visible` pixels
// on BOTH axes. Intermediate sums use long long: the callers bound
// coordinates (the state parser caps them at +/-16384), but the
// arithmetic here must not depend on that.
inline bool rect_intersects_work_area(window_rect rect, work_area area,
                                      int min_visible) {
  const long long ix = std::min(static_cast<long long>(rect.x) + rect.width,
                                static_cast<long long>(area.x) + area.width) -
                       std::max(static_cast<long long>(rect.x),
                                static_cast<long long>(area.x));
  const long long iy =
      std::min(static_cast<long long>(rect.y) + rect.height,
               static_cast<long long>(area.y) + area.height) -
      std::max(static_cast<long long>(rect.y), static_cast<long long>(area.y));
  return ix >= min_visible && iy >= min_visible;
}

// True when `rect` has a real intersection (see
// kMinVisibleIntersection) with at least one of `areas`.
inline bool is_rect_visible_on_any_monitor(
    window_rect rect, const std::vector<work_area>& areas) {
  for (const work_area area : areas) {
    if (rect_intersects_work_area(rect, area, kMinVisibleIntersection)) {
      return true;
    }
  }
  return false;
}

// Converts a WINDOWPLACEMENT rcNormalPosition (workspace coordinates)
// to screen coordinates, using the (rcWork - rcMonitor) offset of the
// window's monitor (Step 4, note 1). `monitor_rect` is
// MONITORINFO::rcMonitor, `area` is the same monitor's rcWork.
inline window_rect placement_to_screen_rect(window_rect normal_position,
                                            window_rect monitor_rect,
                                            work_area area) {
  const int offset_x = area.x - monitor_rect.x;
  const int offset_y = area.y - monitor_rect.y;
  return window_rect{normal_position.x + offset_x,
                     normal_position.y + offset_y, normal_position.width,
                     normal_position.height};
}

// The restore-or-default decision (Step 4):
//   * a saved rect that is still visible on a connected monitor is
//     kept (clamped into the work area it intersects) with its
//     maximized flag;
//   * anything else — no saved state, a corrupt one, or a rect left
//     behind on a disconnected monitor — falls back to the default
//     window rect centered on the PRIMARY monitor (`areas[0]`; the
//     caller enumerates monitors primary-first).
// `areas` empty is defensive only (EnumDisplayMonitors always yields at
// least one monitor): the default rect is returned unclamped.
inline initial_rect resolve_initial_rect(
    std::optional<window_rect> saved, bool saved_maximized,
    const std::vector<work_area>& areas, window_rect default_rect) {
  if (saved.has_value() && !areas.empty() &&
      is_rect_visible_on_any_monitor(*saved, areas)) {
    for (const work_area area : areas) {
      if (rect_intersects_work_area(*saved, area,
                                    kMinVisibleIntersection)) {
        return initial_rect{clamp_rect_to_work_area(*saved, area),
                            saved_maximized};
      }
    }
  }
  if (areas.empty()) {
    return initial_rect{default_rect, false};
  }
  return initial_rect{center_rect_in_work_area(default_rect.width,
                                                default_rect.height,
                                                areas[0]),
                      false};
}

}  // namespace qcore::host::detail
