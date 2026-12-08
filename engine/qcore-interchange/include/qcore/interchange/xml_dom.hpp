// qcore::interchange::xml_dom — bounded, untrusted-input-safe XML DOM
// parser for XMEML, FCPXML, and Premiere .prproj payloads (ORDER 64).
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::interchange {

inline constexpr std::size_t kMaxXmlNodes = 250000;
inline constexpr std::size_t kMaxXmlDepth = 64;
inline constexpr std::size_t kMaxXmlStringBytes = 4ULL * 1024ULL * 1024ULL;

struct xml_node {
  std::string tag;
  std::vector<std::pair<std::string, std::string>> attributes;
  std::string text;
  std::vector<xml_node> children;

  [[nodiscard]] const std::string* attr(std::string_view name) const noexcept;
  [[nodiscard]] const xml_node* find_child(std::string_view child_tag) const noexcept;
  [[nodiscard]] std::string child_text(std::string_view child_tag) const;
};

[[nodiscard]] qcore::result<xml_node> parse_xml(std::string_view input);
[[nodiscard]] std::string escape_xml(std::string_view text);

}  // namespace qcore::interchange
