// qcore::interchange::xml_dom — bounded, untrusted-input-safe XML DOM parser
// (ORDER 64).
#include "qcore/interchange/xml_dom.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "qcore/interchange/errors.hpp"

namespace qcore::interchange {
namespace {

bool is_name_char(char c) noexcept {
  const auto u = static_cast<unsigned char>(c);
  return std::isalnum(u) != 0 || c == '_' || c == '-' || c == ':' || c == '.';
}

std::string unescape_xml(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  std::size_t i = 0;
  while (i < input.size()) {
    if (input[i] != '&') {
      out.push_back(input[i]);
      ++i;
      continue;
    }
    const std::size_t semi = input.find(';', i + 1);
    if (semi == std::string_view::npos || semi - i > 12) {
      out.push_back(input[i]);
      ++i;
      continue;
    }
    const std::string_view ent = input.substr(i + 1, semi - i - 1);
    if (ent == "amp") {
      out.push_back('&');
    } else if (ent == "lt") {
      out.push_back('<');
    } else if (ent == "gt") {
      out.push_back('>');
    } else if (ent == "quot") {
      out.push_back('"');
    } else if (ent == "apos") {
      out.push_back('\'');
    } else if (ent.size() >= 2 && ent[0] == '#') {
      std::uint32_t cp = 0;
      bool ok = true;
      if (ent[1] == 'x' || ent[1] == 'X') {
        for (std::size_t k = 2; k < ent.size(); ++k) {
          const char ch = ent[k];
          cp <<= 4U;
          if (ch >= '0' && ch <= '9') {
            cp |= static_cast<std::uint32_t>(ch - '0');
          } else if (ch >= 'a' && ch <= 'f') {
            cp |= static_cast<std::uint32_t>(ch - 'a' + 10);
          } else if (ch >= 'A' && ch <= 'F') {
            cp |= static_cast<std::uint32_t>(ch - 'A' + 10);
          } else {
            ok = false;
            break;
          }
        }
      } else {
        for (std::size_t k = 1; k < ent.size(); ++k) {
          const char ch = ent[k];
          if (ch < '0' || ch > '9') {
            ok = false;
            break;
          }
          cp = cp * 10U + static_cast<std::uint32_t>(ch - '0');
        }
      }
      if (ok && cp > 0 && cp < 0x80U) {
        out.push_back(static_cast<char>(cp));
      } else {
        out.append(input.substr(i, semi - i + 1));
      }
    } else {
      out.append(input.substr(i, semi - i + 1));
    }
    i = semi + 1;
  }
  return out;
}

class xml_parser {
 public:
  explicit xml_parser(std::string_view input) : input_(input) {}

  qcore::result<xml_node> parse() {
    skip_bom();
    skip_misc();
    if (pos_ >= input_.size() || input_[pos_] != '<') {
      return qcore::result<xml_node>::err(errors::make_error(
          errors::kMalformedXml, "expected root XML element"));
    }
    return parse_element(0);
  }

 private:
  void skip_bom() noexcept {
    if (input_.size() >= 3 &&
        static_cast<unsigned char>(input_[0]) == 0xEFU &&
        static_cast<unsigned char>(input_[1]) == 0xBBU &&
        static_cast<unsigned char>(input_[2]) == 0xBFU) {
      pos_ = 3;
    }
  }

  void skip_ws() noexcept {
    while (pos_ < input_.size() &&
           (input_[pos_] == ' ' || input_[pos_] == '\t' ||
            input_[pos_] == '\r' || input_[pos_] == '\n')) {
      ++pos_;
    }
  }

  void skip_misc() noexcept {
    while (pos_ < input_.size()) {
      skip_ws();
      if (input_.substr(pos_, 2) == "<?") {
        const std::size_t end = input_.find("?>", pos_ + 2);
        pos_ = (end == std::string_view::npos) ? input_.size() : end + 2;
      } else if (input_.substr(pos_, 4) == "<!--") {
        const std::size_t end = input_.find("-->", pos_ + 4);
        pos_ = (end == std::string_view::npos) ? input_.size() : end + 3;
      } else if (input_.substr(pos_, 9) == "<!DOCTYPE") {
        const std::size_t end = input_.find('>', pos_ + 9);
        pos_ = (end == std::string_view::npos) ? input_.size() : end + 1;
      } else {
        break;
      }
    }
  }

  std::string_view parse_name() noexcept {
    const std::size_t start = pos_;
    while (pos_ < input_.size() && is_name_char(input_[pos_])) {
      ++pos_;
    }
    return input_.substr(start, pos_ - start);
  }

  qcore::result<xml_node> parse_element(std::size_t depth) {
    if (depth > kMaxXmlDepth) {
      return qcore::result<xml_node>::err(errors::make_error(
          errors::kLimitExceeded, "XML nesting depth exceeds kMaxXmlDepth"));
    }
    node_count_ += 1;
    if (node_count_ > kMaxXmlNodes) {
      return qcore::result<xml_node>::err(errors::make_error(
          errors::kLimitExceeded, "XML node count exceeds kMaxXmlNodes"));
    }

    // input_[pos_] == '<'
    const std::size_t element_begin = pos_;
    ++pos_;
    const std::string_view tag_sv = parse_name();
    if (tag_sv.empty()) {
      return qcore::result<xml_node>::err(errors::make_error(
          errors::kMalformedXml,
          "empty XML tag name at byte " + std::to_string(pos_)));
    }
    xml_node node;
    node.tag = std::string(tag_sv);

    // Attributes
    while (pos_ < input_.size()) {
      skip_ws();
      if (pos_ >= input_.size()) {
        return qcore::result<xml_node>::err(errors::make_error(
            errors::kMalformedXml,
            "unterminated start tag <" + node.tag + ">"));
      }
      if (input_[pos_] == '>') {
        ++pos_;
        node.text_begin = pos_;
        break;
      }
      if (input_.substr(pos_, 2) == "/>") {
        pos_ += 2;
        node.begin = element_begin;
        node.end = pos_;
        node.text_begin = pos_;
        node.text_end = pos_;
        node.from_source = true;
        return qcore::result<xml_node>::ok(std::move(node));
      }
      const std::string_view attr_name = parse_name();
      if (attr_name.empty()) {
        return qcore::result<xml_node>::err(errors::make_error(
            errors::kMalformedXml,
            "invalid attribute name in <" + node.tag + ">"));
      }
      skip_ws();
      if (pos_ >= input_.size() || input_[pos_] != '=') {
        return qcore::result<xml_node>::err(errors::make_error(
            errors::kMalformedXml,
            "expected '=' after attribute '" + std::string(attr_name) + "'"));
      }
      ++pos_;
      skip_ws();
      if (pos_ >= input_.size() ||
          (input_[pos_] != '"' && input_[pos_] != '\'')) {
        return qcore::result<xml_node>::err(errors::make_error(
            errors::kMalformedXml,
            "expected quote for attribute '" + std::string(attr_name) + "'"));
      }
      const char quote = input_[pos_++];
      const std::size_t val_start = pos_;
      const std::size_t val_end = input_.find(quote, val_start);
      if (val_end == std::string_view::npos) {
        return qcore::result<xml_node>::err(errors::make_error(
            errors::kMalformedXml,
            "unterminated attribute '" + std::string(attr_name) + "'"));
      }
      if (val_end - val_start > kMaxXmlStringBytes) {
        return qcore::result<xml_node>::err(errors::make_error(
            errors::kLimitExceeded, "XML attribute exceeds string limit"));
      }
      node.attributes.emplace_back(
          std::string(attr_name),
          unescape_xml(input_.substr(val_start, val_end - val_start)));
      pos_ = val_end + 1;
    }

    // Children and text
    while (pos_ < input_.size()) {
      if (input_[pos_] == '<') {
        if (input_.substr(pos_, 2) == "</") {
          const std::size_t content_end = pos_;
          pos_ += 2;
          const std::string_view close_tag = parse_name();
          skip_ws();
          if (pos_ >= input_.size() || input_[pos_] != '>') {
            return qcore::result<xml_node>::err(errors::make_error(
                errors::kMalformedXml,
                "unterminated closing tag </" + std::string(close_tag) + ">"));
          }
          ++pos_;
          if (close_tag != node.tag) {
            return qcore::result<xml_node>::err(errors::make_error(
                errors::kMalformedXml,
                "mismatched closing tag </" + std::string(close_tag) +
                    "> for <" + node.tag + ">"));
          }
          node.begin = element_begin;
          node.end = pos_;
          // The text run that follows the start tag: up to the first child
          // element when there is one, otherwise up to the end tag. This DOM
          // joins every text run into `text`; the span is the one a writer may
          // splice, so it stops at the first child.
          node.text_end =
              node.children.empty() ? content_end : node.children.front().begin;
          node.from_source = true;
          return qcore::result<xml_node>::ok(std::move(node));
        }
        if (input_.substr(pos_, 4) == "<!--") {
          const std::size_t end = input_.find("-->", pos_ + 4);
          if (end == std::string_view::npos) {
            return qcore::result<xml_node>::err(errors::make_error(
                errors::kMalformedXml, "unterminated XML comment"));
          }
          pos_ = end + 3;
          continue;
        }
        if (input_.substr(pos_, 9) == "<![CDATA[") {
          const std::size_t end = input_.find("]]>", pos_ + 9);
          if (end == std::string_view::npos) {
            return qcore::result<xml_node>::err(errors::make_error(
                errors::kMalformedXml, "unterminated CDATA section"));
          }
          if (node.text.size() + (end - (pos_ + 9)) > kMaxXmlStringBytes) {
            return qcore::result<xml_node>::err(errors::make_error(
                errors::kLimitExceeded, "XML text exceeds string limit"));
          }
          node.text.append(input_.substr(pos_ + 9, end - (pos_ + 9)));
          pos_ = end + 3;
          continue;
        }
        if (input_.substr(pos_, 2) == "<?") {
          const std::size_t end = input_.find("?>", pos_ + 2);
          pos_ = (end == std::string_view::npos) ? input_.size() : end + 2;
          continue;
        }
        auto child = parse_element(depth + 1);
        if (!child.has_value()) {
          return child;
        }
        node.children.push_back(std::move(child).take_value());
      } else {
        const std::size_t next_lt = input_.find('<', pos_);
        const std::size_t end =
            (next_lt == std::string_view::npos) ? input_.size() : next_lt;
        if (node.text.size() + (end - pos_) > kMaxXmlStringBytes) {
          return qcore::result<xml_node>::err(errors::make_error(
              errors::kLimitExceeded, "XML text exceeds string limit"));
        }
        node.text += unescape_xml(input_.substr(pos_, end - pos_));
        pos_ = end;
      }
    }

    return qcore::result<xml_node>::err(errors::make_error(
        errors::kMalformedXml, "missing closing tag for <" + node.tag + ">"));
  }

  std::string_view input_;
  std::size_t pos_ = 0;
  std::size_t node_count_ = 0;
};

}  // namespace

const std::string* xml_node::attr(std::string_view name) const noexcept {
  for (const auto& [k, v] : attributes) {
    if (k == name) {
      return &v;
    }
  }
  return nullptr;
}

const xml_node* xml_node::find_child(std::string_view child_tag) const noexcept {
  for (const xml_node& child : children) {
    if (child.tag == child_tag) {
      return &child;
    }
  }
  return nullptr;
}

xml_node* xml_node::find_child_mut(std::string_view child_tag) noexcept {
  for (xml_node& child : children) {
    if (child.tag == child_tag) {
      return &child;
    }
  }
  return nullptr;
}

std::string xml_node::child_text(std::string_view child_tag) const {
  const xml_node* child = find_child(child_tag);
  return child != nullptr ? child->text : std::string{};
}

void xml_node::set_child_text(std::string_view child_tag, std::string value) {
  if (xml_node* child = find_child_mut(child_tag); child != nullptr) {
    child->text = std::move(value);
    return;
  }
  xml_node created;
  created.tag = std::string(child_tag);
  created.text = std::move(value);
  children.push_back(std::move(created));
}

qcore::result<xml_node> parse_xml(std::string_view input) {
  xml_parser parser(input);
  return parser.parse();
}

std::string escape_xml(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&apos;";
        break;
      default:
        out.push_back(c);
        break;
    }
  }
  return out;
}

namespace {

void serialize_xml_node(const xml_node& node, std::string& out) {
  out.push_back('<');
  out.append(node.tag);
  for (const auto& [k, v] : node.attributes) {
    out.push_back(' ');
    out.append(k);
    out.append("=\"");
    out.append(escape_xml(v));
    out.push_back('"');
  }
  if (node.children.empty() && node.text.empty()) {
    out.append("/>");
    return;
  }
  out.push_back('>');
  if (!node.text.empty()) {
    out.append(escape_xml(node.text));
  }
  for (const xml_node& child : node.children) {
    serialize_xml_node(child, out);
  }
  out.append("</");
  out.append(node.tag);
  out.push_back('>');
}

}  // namespace

std::string serialize_xml(const xml_node& root) {
  std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n";
  serialize_xml_node(root, out);
  out.push_back('\n');
  return out;
}

qcore::result<std::string> apply_xml_edits(std::string_view source,
                                           std::vector<xml_edit> edits) {
  std::sort(edits.begin(), edits.end(), [](const xml_edit& a, const xml_edit& b) {
    return a.offset < b.offset;
  });
  std::size_t cursor = 0;
  std::string out;
  out.reserve(source.size());
  for (const xml_edit& edit : edits) {
    if (edit.offset < cursor || edit.offset > source.size() ||
        edit.length > source.size() - edit.offset) {
      return qcore::result<std::string>::err(errors::make_error(
          errors::kInternal,
          "prproj: overlapping or out-of-range edit at byte " +
              std::to_string(edit.offset)));
    }
    out.append(source.substr(cursor, edit.offset - cursor));
    out.append(edit.text);
    cursor = edit.offset + edit.length;
  }
  out.append(source.substr(cursor));
  return qcore::result<std::string>::ok(std::move(out));
}

}  // namespace qcore::interchange
