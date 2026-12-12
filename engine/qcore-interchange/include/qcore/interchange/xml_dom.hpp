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
  // Where this element sits in the source that produced it, and where the text
  // that follows its start tag sits. `begin` is the '<' of the start tag and
  // `end` is one past the '>' of the end tag. `text_begin`/`text_end` cover the
  // run between the start tag and the first child (or the end tag, for an
  // element with no children). A writer that must reproduce the source byte for
  // byte splices replacement text into these spans instead of re-serialising.
  // A node built by hand (set_child_text) states no span: from_source is false.
  std::size_t begin = 0;
  std::size_t end = 0;
  std::size_t text_begin = 0;
  std::size_t text_end = 0;
  bool from_source = false;

  [[nodiscard]] const std::string* attr(std::string_view name) const noexcept;
  [[nodiscard]] const xml_node* find_child(std::string_view child_tag) const noexcept;
  [[nodiscard]] xml_node* find_child_mut(std::string_view child_tag) noexcept;
  [[nodiscard]] std::string child_text(std::string_view child_tag) const;
  void set_child_text(std::string_view child_tag, std::string value);
};

// One replacement of a byte range in a source document. `text` is inserted
// verbatim: the caller escapes it. An edit with an empty `text` deletes the
// range.
struct xml_edit {
  std::size_t offset = 0;
  std::size_t length = 0;
  std::string text;
};

[[nodiscard]] qcore::result<xml_node> parse_xml(std::string_view input);
[[nodiscard]] std::string escape_xml(std::string_view text);
[[nodiscard]] std::string serialize_xml(const xml_node& root);

// Applies an edit list to the source it was collected from and returns the
// spliced document. Every byte outside the edited ranges is the source's own
// byte, so a document with no edits comes back unchanged. Edits are applied in
// offset order; overlapping edits are refused rather than resolved.
[[nodiscard]] qcore::result<std::string> apply_xml_edits(
    std::string_view source, std::vector<xml_edit> edits);

}  // namespace qcore::interchange
