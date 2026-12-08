// Portable path-containment logic for qcore::security (Phase 05 PR 1).
// Compiled on both Windows and Linux so path-prefix, traversal, and
// extended-prefix normalization are verified by local Linux clang-tidy and
// GoogleTest suites as well as Windows CI.
#include "qcore/security/process_hardening.hpp"

#include <cstddef>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/path_text.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#endif

namespace qcore::security {
namespace {

using string_type = std::filesystem::path::string_type;

#ifdef _WIN32

std::filesystem::path strip_win32_extended_prefix(
    const std::filesystem::path& input) {
  std::wstring raw = input.native();
  std::replace(raw.begin(), raw.end(), L'/', L'\\');
  constexpr std::wstring_view kUncPrefix = L"\\\\?\\UNC\\";
  constexpr std::wstring_view kExtendedPrefix = L"\\\\?\\";
  constexpr std::wstring_view kDevicePrefix = L"\\\\.\\";

  if (raw.size() >= kUncPrefix.size() &&
      ::CompareStringOrdinal(raw.data(), static_cast<int>(kUncPrefix.size()),
                             kUncPrefix.data(),
                             static_cast<int>(kUncPrefix.size()),
                             TRUE) == CSTR_EQUAL) {
    return std::filesystem::path(L"\\\\" + raw.substr(kUncPrefix.size()));
  }
  if (raw.size() >= kExtendedPrefix.size() &&
      std::wstring_view(raw).starts_with(kExtendedPrefix)) {
    return std::filesystem::path(raw.substr(kExtendedPrefix.size()));
  }
  if (raw.size() >= kDevicePrefix.size() &&
      std::wstring_view(raw).starts_with(kDevicePrefix)) {
    // SEC-04: the DOS device prefix (\\.\\) names devices and pipes
    // (\\.\PhysicalDrive0, \\.\pipe\...), never a contained file
    // path. Reject it outright (empty path -> not absolute -> false)
    // instead of normalizing it into an accepted drive path.
    return std::filesystem::path{};
  }
  return std::filesystem::path(std::move(raw));
}

bool components_equal(const string_type& a, const string_type& b) {
  if (a.size() != b.size()) {
    return false;
  }
  if (a.empty()) {
    return true;
  }
  if (a.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return false;
  }
  const auto length = static_cast<int>(a.size());
  return ::CompareStringOrdinal(a.data(), length, b.data(), length, TRUE) ==
         CSTR_EQUAL;
}

bool is_dot_component(const string_type& component) {
  return component == L".";
}

bool is_dotdot_component(const string_type& component) {
  return component == L"..";
}

#else

std::filesystem::path strip_win32_extended_prefix(
    const std::filesystem::path& input) {
  return input;
}

bool components_equal(const string_type& a, const string_type& b) {
  return a == b;
}

bool is_dot_component(const string_type& component) {
  return component == ".";
}

bool is_dotdot_component(const string_type& component) {
  return component == "..";
}

#endif

// Collects non-empty, non-`.` path components. Returns false if any `..`
// component is encountered (fail-closed: callers must pass canonical final
// paths, never uncanonicalized traversal strings).
bool extract_clean_components(const std::filesystem::path& path,
                              std::vector<string_type>& out) {
  out.clear();
  for (const std::filesystem::path& part : path) {
    const string_type& native = part.native();
    if (native.empty() || is_dot_component(native)) {
      continue;
    }
    if (is_dotdot_component(native)) {
      return false;
    }
    out.push_back(native);
  }
  return !out.empty();
}

}  // namespace

bool is_path_within(const path_containment_query& query) {
  if (query.root.empty() || query.candidate.empty()) {
    return false;
  }

  const std::filesystem::path clean_root =
      strip_win32_extended_prefix(query.root);
  const std::filesystem::path clean_candidate =
      strip_win32_extended_prefix(query.candidate);

  // One absolute-path rule for the whole tree: qcore::is_absolute_path_utf8
  // (qcore/path_text.hpp). std::filesystem::path::is_absolute answers by
  // platform -- "/x" is not absolute on Windows, "C:/x" is not absolute on
  // POSIX -- so containment used to disagree with the host's activation
  // check about the same text. The component comparison below is unchanged
  // and still decides the answer.
  if (!qcore::is_absolute_path_utf8(qcore::path_to_utf8(clean_root)) ||
      !qcore::is_absolute_path_utf8(qcore::path_to_utf8(clean_candidate))) {
    return false;
  }

  std::vector<string_type> root_parts;
  std::vector<string_type> candidate_parts;
  if (!extract_clean_components(clean_root, root_parts) ||
      !extract_clean_components(clean_candidate, candidate_parts)) {
    return false;
  }

  if (candidate_parts.size() < root_parts.size()) {
    return false;
  }

  for (std::size_t i = 0; i < root_parts.size(); ++i) {
    if (!components_equal(root_parts[i], candidate_parts[i])) {
      return false;
    }
  }
  // SEC-04: candidate == root (same component count, all equal) is
  // WITHIN by definition — containment is within-or-equal, pinned by
  // PathWithinAcceptsExactAndDescendant. Callers that need strict
  // descent (a file strictly inside the root) get it from the file
  // checks around this predicate (directories are rejected as files
  // by open_file_no_reparse), not from weakening containment itself.
  return true;
}

}  // namespace qcore::security
