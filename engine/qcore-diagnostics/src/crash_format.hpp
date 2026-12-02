// qcore::diagnostics crash-format internals (v0.2.1).
//
// Pure, platform-independent helpers for the zero-allocation crash
// path: the atomic re-entrancy guard, fixed-size frame storage, a
// manual UTC timestamp formatter (no CRT stdio), and the fixed-buffer
// JSON writer the exception filter uses. Nothing here allocates,
// locks, or throws; every write is bounded and truncation degrades
// the report instead of corrupting it.
//
// JSON schema (shared byte-for-byte in key order with the public
// write_crash_report): core fields first — version, git_commit,
// build_type, compiler, exception_code, exception_address,
// module_base, dump_written, report_truncated, breadcrumbs_available,
// pid, timestamp, memory — then stack_trace, then breadcrumbs. Core
// fields are always written completely; truncation can only drop
// tail entries (breadcrumbs first, then frames).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

#include "qcore/logging.hpp"

namespace qcore::diagnostics::detail {

// Atomic re-entrancy guard for the exception filter. The first
// try_enter() succeeds; every later one fails until reset(). The
// filter treats a failed try_enter() as "another crash is already
// being handled (or this handler itself crashed)" and returns
// immediately without touching the dump, the report, or the log.
class reentrancy_guard {
 public:
  reentrancy_guard() = default;
  reentrancy_guard(const reentrancy_guard&) = delete;
  reentrancy_guard& operator=(const reentrancy_guard&) = delete;
  reentrancy_guard(reentrancy_guard&&) = delete;
  reentrancy_guard& operator=(reentrancy_guard&&) = delete;
  ~reentrancy_guard() = default;

  bool try_enter() noexcept {
    return !active_.exchange(true, std::memory_order_acq_rel);
  }
  void reset() noexcept { active_.store(false, std::memory_order_release); }

 private:
  std::atomic<bool> active_{false};
};

// One resolved stack frame in fixed storage (no std::string).
struct fixed_frame {
  std::uint64_t address = 0;
  char function[256] = {};
  char file[260] = {};
  std::uint32_t line = 0;
};

// Everything the fixed-buffer writer needs, gathered by the filter
// into static storage before formatting.
struct fixed_crash_data {
  std::string_view version;
  std::string_view git_commit;
  std::string_view build_type;
  std::string_view compiler;
  // Named _value for the same reason crash_report uses
  // exception_code_hex: MSVC's excpt.h defines `exception_code` as a
  // macro for `_exception_code`, so the plain name can never be a
  // member in a TU that includes windows.h (CI run #65, C2039).
  std::uint32_t exception_code_value = 0;
  std::uint64_t exception_address = 0;
  std::uint64_t module_base = 0;
  bool dump_written = false;
  // GetLastError() captured immediately after a failed
  // MiniDumpWriteDump (0 when the dump was written): the report must
  // say WHY the dump failed, not just that it did.
  std::uint32_t dump_error = 0;
  bool breadcrumbs_available = false;
  std::uint32_t pid = 0;
  char timestamp[32] = {};  // pre-formatted ISO 8601 UTC
  std::uint64_t working_set_bytes = 0;
  std::uint64_t private_bytes = 0;
  std::uint64_t peak_working_set_bytes = 0;
  std::span<const fixed_frame> frames;
  std::span<const qcore::logging::breadcrumb_snapshot> breadcrumbs;
};

// UTC timestamp components as a named struct (Zero-Surprise rule:
// six adjacent unsigned parameters would be trivially swappable).
struct utc_timestamp_parts {
  unsigned year = 0;
  unsigned month = 0;
  unsigned day = 0;
  unsigned hour = 0;
  unsigned minute = 0;
  unsigned second = 0;
};

// Formats "YYYY-MM-DDTHH:MM:SSZ" into out[32] with manual digit
// writes — no snprintf, no CRT stdio in the crash path.
inline void format_timestamp_utc(char (&out)[32],
                                 const utc_timestamp_parts& parts) noexcept {
  const auto put2 = [&out](std::size_t pos, unsigned value) {
    out[pos] = static_cast<char>('0' + (value / 10U) % 10U);
    out[pos + 1] = static_cast<char>('0' + value % 10U);
  };
  out[0] = static_cast<char>('0' + (parts.year / 1000U) % 10U);
  out[1] = static_cast<char>('0' + (parts.year / 100U) % 10U);
  out[2] = static_cast<char>('0' + (parts.year / 10U) % 10U);
  out[3] = static_cast<char>('0' + parts.year % 10U);
  out[4] = '-';
  put2(5, parts.month);
  out[7] = '-';
  put2(8, parts.day);
  out[10] = 'T';
  put2(11, parts.hour);
  out[13] = ':';
  put2(14, parts.minute);
  out[16] = ':';
  put2(17, parts.second);
  out[19] = 'Z';
  out[20] = '\0';
}

namespace fixed_json {

// Bounded append cursor over a caller-owned buffer. Appends that do
// not fit set `overflowed` and write nothing (never a partial token).
struct writer {
  char* data;
  std::size_t capacity;
  std::size_t length = 0;
  bool overflowed = false;

  std::size_t remaining() const noexcept { return capacity - length; }

  void append(std::string_view text) noexcept {
    if (text.size() > remaining()) {
      overflowed = true;
      return;
    }
    std::memcpy(data + length, text.data(), text.size());
    length += text.size();
  }

  // Appends a quoted, escaped JSON string (same escaping rules as the
  // public writer: \" \\ \b \f \n \r \t, \u00XX for other controls).
  void append_string(std::string_view value) noexcept {
    append("\"");
    for (const char c : value) {
      switch (c) {
        case '"':
          append("\\\"");
          break;
        case '\\':
          append("\\\\");
          break;
        case '\b':
          append("\\b");
          break;
        case '\f':
          append("\\f");
          break;
        case '\n':
          append("\\n");
          break;
        case '\r':
          append("\\r");
          break;
        case '\t':
          append("\\t");
          break;
        default: {
          const auto byte = static_cast<unsigned char>(c);
          if (byte < 0x20U) {
            char escaped[7] = "\\u00";
            constexpr char kHex[] = "0123456789abcdef";
            escaped[4] = kHex[(byte >> 4U) & 0xFU];
            escaped[5] = kHex[byte & 0xFU];
            escaped[6] = '\0';
            append(std::string_view(escaped, 6));
          } else {
            append(std::string_view(&c, 1));
          }
          break;
        }
      }
    }
    append("\"");
  }

  void append_u64(std::uint64_t value) noexcept {
    char digits[20];
    std::size_t count = 0;
    if (value == 0) {
      digits[count++] = '0';
    }
    while (value > 0) {
      digits[count++] = static_cast<char>('0' + value % 10U);
      value /= 10U;
    }
    // digits are reversed; emit back to front.
    char ordered[20];
    for (std::size_t i = 0; i < count; ++i) {
      ordered[i] = digits[count - 1 - i];
    }
    append(std::string_view(ordered, count));
  }

  void append_hex64(std::uint64_t value) noexcept {
    char text[19] = "0x";
    constexpr char kHex[] = "0123456789ABCDEF";
    for (int i = 0; i < 16; ++i) {
      text[2 + i] = kHex[(value >> (60 - 4 * i)) & 0xFU];
    }
    text[18] = '\0';
    append(std::string_view(text, 18));
  }

  void append_hex32(std::uint32_t value) noexcept {
    char text[11] = "0x";
    constexpr char kHex[] = "0123456789ABCDEF";
    for (int i = 0; i < 8; ++i) {
      text[2 + i] = kHex[(value >> (28 - 4 * i)) & 0xFU];
    }
    text[10] = '\0';
    append(std::string_view(text, 10));
  }

  void append_bool(bool value) noexcept {
    append(value ? "true" : "false");
  }
};

// Worst-case escaped size of one frame/crumb entry, used to decide
// whether an entry fits before writing it (entries are never split).
constexpr std::size_t kEntryScratchBytes = 4096;
constexpr std::size_t kClosingReserveBytes = 64;

inline void format_frame_entry(writer& out, const fixed_frame& frame) noexcept {
  char address[19] = "0x";
  constexpr char kHex[] = "0123456789ABCDEF";
  for (int i = 0; i < 16; ++i) {
    address[2 + i] = kHex[(frame.address >> (60 - 4 * i)) & 0xFU];
  }
  address[18] = '\0';
  out.append("    {\n      \"address\": ");
  out.append_string(std::string_view(address, 18));
  out.append(",\n      \"function\": ");
  out.append_string(std::string_view(frame.function));
  out.append(",\n      \"file\": ");
  out.append_string(std::string_view(frame.file));
  out.append(",\n      \"line\": ");
  out.append_u64(frame.line);
  out.append("\n    }");
}

inline void format_crumb_entry(
    writer& out, const qcore::logging::breadcrumb_snapshot& crumb) noexcept {
  out.append("    {\n      \"timestamp\": ");
  out.append_string(std::string_view(crumb.timestamp));
  out.append(",\n      \"level\": ");
  out.append_string(std::string_view(crumb.level));
  out.append(",\n      \"source\": ");
  out.append_string(std::string_view(crumb.source));
  out.append(",\n      \"message\": ");
  out.append_string(std::string_view(crumb.message));
  out.append("\n    }");
}

}  // namespace fixed_json

// Formats the full crash report into `out` (caller-owned, typically a
// 64 KiB static buffer) and returns the byte length written. Core
// fields are written first and always fit; stack frames and
// breadcrumbs follow and are dropped (never split) when space runs
// out, in which case "report_truncated" is patched to true. The
// output is always valid, closed JSON.
inline std::size_t format_crash_report_fixed(
    std::span<char> out, const fixed_crash_data& data) noexcept {
  using fixed_json::kClosingReserveBytes;
  using fixed_json::kEntryScratchBytes;
  using fixed_json::writer;

  writer w{out.data(), out.size()};
  w.append("{\n  \"version\": ");
  w.append_string(data.version);
  w.append(",\n  \"git_commit\": ");
  w.append_string(data.git_commit);
  w.append(",\n  \"build_type\": ");
  w.append_string(data.build_type);
  w.append(",\n  \"compiler\": ");
  w.append_string(data.compiler);
  w.append(",\n  \"exception_code\": ");
  char code[11] = "0x";
  constexpr char kHex[] = "0123456789ABCDEF";
  for (int i = 0; i < 8; ++i) {
    code[2 + i] = kHex[(data.exception_code_value >> (28 - 4 * i)) & 0xFU];
  }
  code[10] = '\0';
  w.append_string(std::string_view(code, 10));
  w.append(",\n  \"exception_address\": ");
  char address[19] = "0x";
  for (int i = 0; i < 16; ++i) {
    address[2 + i] = kHex[(data.exception_address >> (60 - 4 * i)) & 0xFU];
  }
  address[18] = '\0';
  w.append_string(std::string_view(address, 18));
  w.append(",\n  \"module_base\": ");
  for (int i = 0; i < 16; ++i) {
    address[2 + i] = kHex[(data.module_base >> (60 - 4 * i)) & 0xFU];
  }
  w.append_string(std::string_view(address, 18));
  w.append(",\n  \"dump_written\": ");
  w.append_bool(data.dump_written);
  w.append(",\n  \"dump_error\": ");
  w.append_u64(data.dump_error);
  w.append(",\n  \"report_truncated\": ");
  const std::size_t truncated_offset = w.length;
  w.append("false");
  w.append(",\n  \"breadcrumbs_available\": ");
  w.append_bool(data.breadcrumbs_available);
  w.append(",\n  \"pid\": ");
  w.append_u64(data.pid);
  w.append(",\n  \"timestamp\": ");
  w.append_string(std::string_view(data.timestamp));
  w.append(",\n  \"memory\": {\n    \"working_set_bytes\": ");
  w.append_u64(data.working_set_bytes);
  w.append(",\n    \"private_bytes\": ");
  w.append_u64(data.private_bytes);
  w.append(",\n    \"peak_working_set_bytes\": ");
  w.append_u64(data.peak_working_set_bytes);
  w.append("\n  },\n  \"stack_trace\": [");

  bool truncated = w.overflowed;
  bool first = true;
  for (const fixed_frame& frame : data.frames) {
    char scratch[kEntryScratchBytes];
    writer entry{scratch, sizeof(scratch)};
    if (!first) {
      entry.append(",\n");
    } else {
      entry.append("\n");
    }
    fixed_json::format_frame_entry(entry, frame);
    if (entry.overflowed ||
        entry.length + kClosingReserveBytes > w.remaining()) {
      truncated = true;
      break;
    }
    w.append(std::string_view(scratch, entry.length));
    first = false;
  }
  if (!data.frames.empty() && !first) {
    w.append("\n  ");
  }
  w.append("],\n  \"breadcrumbs\": [");
  first = true;
  for (const qcore::logging::breadcrumb_snapshot& crumb : data.breadcrumbs) {
    char scratch[kEntryScratchBytes];
    writer entry{scratch, sizeof(scratch)};
    if (!first) {
      entry.append(",\n");
    } else {
      entry.append("\n");
    }
    fixed_json::format_crumb_entry(entry, crumb);
    if (entry.overflowed ||
        entry.length + kClosingReserveBytes > w.remaining()) {
      truncated = true;
      break;
    }
    w.append(std::string_view(scratch, entry.length));
    first = false;
  }
  if (!data.breadcrumbs.empty() && !first) {
    w.append("\n  ");
  }
  w.append("]\n}\n");

  if (truncated && truncated_offset + 5 <= w.length) {
    // Patch "false" -> "true " (same width; the trailing space is
    // valid JSON whitespace before the comma).
    std::memcpy(out.data() + truncated_offset, "true ", 5);
  }
  return w.length;
}

}  // namespace qcore::diagnostics::detail
