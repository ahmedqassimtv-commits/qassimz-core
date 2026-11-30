// qcore::host::detail — window-state file format (Phase 3, Step 4).
//
// The file lives at %LOCALAPPDATA%\<app_id>\host\window_state.json and
// holds the last window rect + maximized flag, so the next launch
// restores them (Step 4). One JSON object, one line:
//
//   {"v":1,"x":100,"y":120,"width":1280,"height":800,"maximized":false}
//
//   * x/y/width/height: the WINDOW rect (frame included) in SCREEN
//     coordinates (physical pixels — the same units as GetWindowRect
//     and MONITORINFO::rcWork). The 1280x800 default is a CLIENT size
//     in DIPs and is converted by the caller, never stored here.
//   * maximized: whether the window was maximized when it closed.
//   * v: format version, must be 1.
//
// The parser is strict on purpose (same spirit as the bridge's message
// validation): exactly these six keys, each once, no unknown keys, no
// trailing data, sane ranges — anything else is rejected and the caller
// treats the state as absent (first-launch behaviour). The parser is
// hand-rolled and dependency-free: the window module must not depend
// on the bridge's message parser, which belongs to the protocol layer.
//
// No I/O here: serialize/parse over strings only. The atomic write
// (temp file + replace) lives in window.cpp.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace qcore::host::detail {

struct window_state {
  int x;
  int y;
  int width;
  int height;
  bool maximized;
};

// Bounds the parser accepts. A rect outside these is corrupt input, not
// a window: x/y are capped so x+width / y+height can never overflow an
// int, and width/height are capped well above any real window.
inline constexpr int kStateCoordMax = 16384;
inline constexpr int kStateSizeMax = 16384;

// Serializes to the canonical one-line form (fixed key order, no
// spaces) — the form the parser accepts.
inline std::string serialize_window_state(const window_state& state) {
  std::string out = "{\"v\":1,\"x\":";
  out += std::to_string(state.x);
  out += ",\"y\":";
  out += std::to_string(state.y);
  out += ",\"width\":";
  out += std::to_string(state.width);
  out += ",\"height\":";
  out += std::to_string(state.height);
  out += ",\"maximized\":";
  out += state.maximized ? "true}" : "false}";
  return out;
}

namespace window_state_detail {

inline bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

inline void skip_space(std::string_view text, std::size_t& pos) {
  while (pos < text.size() && is_space(text[pos])) {
    ++pos;
  }
}

// Parses a JSON integer (optional '-' + digits) at `pos`; on success
// advances `pos` past it and returns the value. Rejects empty input,
// a lone '-', non-digits, and values whose magnitude exceeds 1,000,000
// (far above the accepted ranges — the guard exists only so the
// accumulation below can never overflow).
// NOTE (run #33): returns std::optional<int> instead of taking an
// `int&` out-parameter — the adjacent `std::size_t& pos` + `int& value`
// tripped bugprone-easily-swappable-parameters.
inline std::optional<int> parse_int(std::string_view text,
                                     std::size_t& pos) {
  if (pos >= text.size()) {
    return std::nullopt;
  }
  bool negative = false;
  if (text[pos] == '-') {
    negative = true;
    ++pos;
  }
  if (pos >= text.size() || text[pos] < '0' || text[pos] > '9') {
    return std::nullopt;
  }
  long long acc = 0;
  while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
    acc = acc * 10 + (text[pos] - '0');
    if (acc > 1000000) {
      return std::nullopt;
    }
    ++pos;
  }
  return static_cast<int>(negative ? -acc : acc);
}

// Parses a JSON string literal (no escapes — the keys are fixed ASCII
// words) at `pos`; on success advances `pos` past the closing quote
// and stores the contents.
inline bool parse_string(std::string_view text, std::size_t& pos,
                         std::string_view& value) {
  if (pos >= text.size() || text[pos] != '"') {
    return false;
  }
  ++pos;
  const std::size_t start = pos;
  while (pos < text.size() && text[pos] != '"') {
    if (text[pos] == '\\') {
      return false;  // No escapes in this format.
    }
    ++pos;
  }
  if (pos >= text.size()) {
    return false;
  }
  value = text.substr(start, pos - start);
  ++pos;  // Closing quote.
  return true;
}

// Parses a JSON literal `true`/`false` at `pos`; on success advances
// `pos` past it and returns the value.
// NOTE (run #33): returns std::optional<bool> for the same reason as
// parse_int (bugprone-easily-swappable-parameters on `pos` + `value`).
inline std::optional<bool> parse_bool(std::string_view text,
                                       std::size_t& pos) {
  if (text.substr(pos, 4) == "true") {
    pos += 4;
    return true;
  }
  if (text.substr(pos, 5) == "false") {
    pos += 5;
    return false;
  }
  return std::nullopt;
}

inline bool in_coord_range(int v) {
  return v >= -kStateCoordMax && v <= kStateCoordMax;
}

}  // namespace window_state_detail

// Strict parse of the canonical form. Accepts any order of the six
// keys and insignificant whitespace; rejects everything else
// (unknown/duplicate/missing keys, wrong version, out-of-range
// numbers, trailing data).
inline std::optional<window_state> parse_window_state(
    std::string_view text) {
  using namespace window_state_detail;
  std::size_t pos = 0;
  skip_space(text, pos);
  if (pos >= text.size() || text[pos] != '{') {
    return std::nullopt;
  }
  ++pos;

  int version = -1;
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  bool maximized = false;
  unsigned seen = 0;  // One bit per key, in first-seen order.
  bool first = true;
  while (true) {
    skip_space(text, pos);
    if (pos >= text.size()) {
      return std::nullopt;
    }
    if (text[pos] == '}' && !first) {
      ++pos;
      break;
    }
    if (!first) {
      if (text[pos] != ',') {
        return std::nullopt;
      }
      ++pos;
      skip_space(text, pos);
    }
    first = false;
    std::string_view key;
    if (!parse_string(text, pos, key)) {
      return std::nullopt;
    }
    skip_space(text, pos);
    if (pos >= text.size() || text[pos] != ':') {
      return std::nullopt;
    }
    ++pos;
    skip_space(text, pos);
    unsigned bit = 0;
    if (key == "v") {
      bit = 1u << 0;
      const std::optional<int> parsed = parse_int(text, pos);
      if (!parsed.has_value()) {
        return std::nullopt;
      }
      version = parsed.value();
    } else if (key == "x") {
      bit = 1u << 1;
      const std::optional<int> parsed = parse_int(text, pos);
      if (!parsed.has_value()) {
        return std::nullopt;
      }
      x = parsed.value();
    } else if (key == "y") {
      bit = 1u << 2;
      const std::optional<int> parsed = parse_int(text, pos);
      if (!parsed.has_value()) {
        return std::nullopt;
      }
      y = parsed.value();
    } else if (key == "width") {
      bit = 1u << 3;
      const std::optional<int> parsed = parse_int(text, pos);
      if (!parsed.has_value()) {
        return std::nullopt;
      }
      width = parsed.value();
    } else if (key == "height") {
      bit = 1u << 4;
      const std::optional<int> parsed = parse_int(text, pos);
      if (!parsed.has_value()) {
        return std::nullopt;
      }
      height = parsed.value();
    } else if (key == "maximized") {
      bit = 1u << 5;
      const std::optional<bool> parsed = parse_bool(text, pos);
      if (!parsed.has_value()) {
        return std::nullopt;
      }
      maximized = parsed.value();
    } else {
      return std::nullopt;  // Unknown key.
    }
    if ((seen & bit) != 0) {
      return std::nullopt;  // Duplicate key.
    }
    seen |= bit;
  }
  skip_space(text, pos);
  if (pos != text.size()) {
    return std::nullopt;  // Trailing data.
  }
  if (seen != 0b111111) {
    return std::nullopt;  // Missing key.
  }
  if (version != 1) {
    return std::nullopt;
  }
  if (!in_coord_range(x) || !in_coord_range(y)) {
    return std::nullopt;
  }
  if (width < 1 || width > kStateSizeMax || height < 1 ||
      height > kStateSizeMax) {
    return std::nullopt;
  }
  return window_state{x, y, width, height, maximized};
}

}  // namespace qcore::host::detail
