// qcore::config — typed key/value configuration (Phase 2 foundation slice).
//
// File format: one `key = value` pair per line. Blank lines and lines whose
// first non-whitespace character is `#` are skipped. Values are taken
// literally (a `#` later in a line is part of the value, not a comment).
// Duplicate keys and malformed lines are errors naming the line number.
// Keys are non-empty and contain only lowercase ascii letters, digits,
// underscore and dot.
//
// Error codes: missing key is kNotFound, a value that does not parse is
// kInvalidArgument, an unreadable file is kIoError.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qcore {

// The implicit move constructor is implicitly noexcept, but clang-tidy's
// analyzer finds a throwing path through unordered_map's rehash fallback
// (_Assign_grow). That path only triggers with unequal allocators, which
// cannot happen with std::allocator, so the move is noexcept in practice;
// this is a false positive for bugprone-exception-escape.
// NOLINTNEXTLINE(bugprone-exception-escape)
class config {
 public:
  // Explicit default constructor, deliberately NOT noexcept: the implicit
  // default constructor is implicitly noexcept, but constructing the
  // unordered_map store can throw, which bugprone-exception-escape flags
  // (run #13). Defined in config.cpp (not = default, which would keep the
  // implicit noexcept).
  config();

  static result<config> load_file(const std::filesystem::path& path);

  // Parses the same format as load_file, without touching the filesystem.
  static result<config> from_string(std::string_view text);

  result<std::string> get_string(std::string_view key) const;

  // Strict integer parsing (std::from_chars): optional leading '-', digits
  // only, no trailing junk, no overflow. "+12" and "12x" are errors.
  result<std::int64_t> get_int(std::string_view key) const;

  // Accepts exactly "true", "false", "1" or "0" — nothing else.
  result<bool> get_bool(std::string_view key) const;

  // Strict floating-point parsing (std::from_chars): no trailing junk.
  result<double> get_double(std::string_view key) const;

  result<void> set(std::string_view key, std::string value);
  // String literals bind here, not to the bool overload: a const char*
  // would otherwise convert to bool (a standard conversion, which beats
  // the user-defined conversion to std::string).
  result<void> set(std::string_view key, const char* value);
  result<void> set(std::string_view key, std::int64_t value);
  result<void> set(std::string_view key, bool value);
  result<void> set(std::string_view key, double value);

  // Reads every environment variable whose name starts with `prefix`,
  // strips the prefix and lowercases the rest to form the key. A variable
  // whose stripped key is empty or fails key validation is an error
  // (kInvalidArgument); previously loaded keys are overwritten. Note that
  // an empty prefix matches every variable, so pass a real prefix
  // (e.g. "QCORE_").
  result<void> load_environment(std::string_view prefix);

  bool contains(std::string_view key) const;

  // All keys, sorted, for deterministic iteration.
  std::vector<std::string> keys() const;

 private:
  std::unordered_map<std::string, std::string> store_;
};

}  // namespace qcore
