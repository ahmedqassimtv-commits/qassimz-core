// ORDER 66 (image audit finding 2): locale-independent, non-throwing number
// parsing for the image parsers.
//
// std::stoul, std::stoi and std::stod throw std::invalid_argument or
// std::out_of_range, and they read the decimal separator from the current C
// locale. Neither is allowed here: no exception may cross a public API, and a
// file's numbers must not depend on the machine's locale (the F-17 class that
// qcore-json already fixed with strtod_l). std::from_chars throws nothing,
// ignores the locale, and rejects trailing junk, so a malformed attribute
// becomes kBadFormat instead of a silent zero or an IPC "handler failed".
#pragma once

#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>

namespace qcore::image::detail {

// Attribute values arrive with the surrounding whitespace XML allows.
inline std::string_view trim_ascii_space(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' ||
                             text.front() == '\n' || text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' ||
                             text.back() == '\n' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

// Strict integral parse: the whole trimmed text must be one number that fits
// T. Junk, trailing junk and out-of-range values are all nullopt.
template <typename T>
std::optional<T> parse_integer(std::string_view text) {
    static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>,
                  "parse_integer needs a non-bool integral type");
    text = trim_ascii_space(text);
    if (text.empty()) {
        return std::nullopt;
    }
    // MSVC's std::string_view::iterator is a class, not a pointer, so
    // from_chars needs real pointers: data() and data() + size().
    const char* const first = text.data();
    const char* const last = first + text.size();
    if constexpr (std::is_signed_v<T>) {
        std::int64_t value = 0;
        const auto parsed = std::from_chars(first, last, value);
        if (parsed.ec != std::errc{} || parsed.ptr != last) {
            return std::nullopt;
        }
        if (value < static_cast<std::int64_t>(std::numeric_limits<T>::min()) ||
            value > static_cast<std::int64_t>(std::numeric_limits<T>::max())) {
            return std::nullopt;
        }
        return static_cast<T>(value);
    } else {
        std::uint64_t value = 0;
        const auto parsed = std::from_chars(first, last, value);
        if (parsed.ec != std::errc{} || parsed.ptr != last) {
            return std::nullopt;
        }
        if (value > static_cast<std::uint64_t>(std::numeric_limits<T>::max())) {
            return std::nullopt;
        }
        return static_cast<T>(value);
    }
}

// Strict floating-point parse. Rejects junk, trailing junk, values that
// overflow a double, and the non-finite spellings from_chars accepts ("inf",
// "nan"), because every caller feeds the result to a cast or a clamp.
inline std::optional<double> parse_double(std::string_view text) {
    text = trim_ascii_space(text);
    if (text.empty()) {
        return std::nullopt;
    }
    const char* const first = text.data();
    const char* const last = first + text.size();
    double value = 0.0;
    const auto parsed = std::from_chars(first, last, value);
    if (parsed.ec != std::errc{} || parsed.ptr != last) {
        return std::nullopt;
    }
    if (!std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

}  // namespace qcore::image::detail
