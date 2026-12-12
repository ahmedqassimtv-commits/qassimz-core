#include "pe_image.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/plugin/aex/errors.hpp"

namespace qcore::plugin::aex::detail {
namespace {

constexpr std::string_view kCategory = "qcore.plugin";
constexpr std::uint32_t kMaxExports = 4096U;
constexpr std::uint32_t kMaxResourceEntries = 256U;
constexpr std::uint32_t kMaxSections = 96U;
constexpr std::size_t kMaxNameLength = 512U;
constexpr std::uint16_t kRtVersion = 16U;
constexpr std::size_t kMaxVersionDepth = 5U;

template <typename T>
result<T> fail(int code, std::string message) {
  return result<T>::err(make_error(code, std::move(message), std::string(kCategory)));
}

bool read_u16(std::span<const std::uint8_t> bytes, std::size_t offset,
              std::uint16_t& out) {
  if (offset > bytes.size() || bytes.size() - offset < 2U) {
    return false;
  }
  const auto low = static_cast<std::uint32_t>(bytes[offset]);
  const auto high = static_cast<std::uint32_t>(bytes[offset + 1U]);
  out = static_cast<std::uint16_t>(low | (high << 8U));
  return true;
}

bool read_u32(std::span<const std::uint8_t> bytes, std::size_t offset,
              std::uint32_t& out) {
  if (offset > bytes.size() || bytes.size() - offset < 4U) {
    return false;
  }
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4U; ++i) {
    value |= static_cast<std::uint32_t>(bytes[offset + i]) << (8U * i);
  }
  out = value;
  return true;
}

std::size_t align4(std::size_t value) {
  return (value + 3U) & ~static_cast<std::size_t>(3U);
}

// UTF-16LE to UTF-8 for the BMP only. A surrogate pair is not combined: it is
// not reachable in the strings this adapter reads (keys and version strings),
// and guessing at one would be worse than the replacement byte below.
std::string utf16_to_utf8(std::span<const std::uint8_t> bytes,
                          std::size_t char_count) {
  std::string out;
  out.reserve(char_count);
  for (std::size_t i = 0; i < char_count; ++i) {
    std::uint16_t raw = 0;
    if (!read_u16(bytes, i * 2U, raw)) {
      break;
    }
    // Widen before shifting: a std::uint16_t operand promotes to int, and a
    // signed shift is exactly what bugprone-signed-bitwise refuses.
    const std::uint32_t unit = raw;
    if (unit == 0U) {
      break;
    }
    if (unit < 0x80U) {
      out.push_back(static_cast<char>(unit));
    } else if (unit < 0x800U) {
      out.push_back(static_cast<char>(0xC0U | (unit >> 6U)));
      out.push_back(static_cast<char>(0x80U | (unit & 0x3FU)));
    } else {
      out.push_back(static_cast<char>(0xE0U | (unit >> 12U)));
      out.push_back(static_cast<char>(0x80U | ((unit >> 6U) & 0x3FU)));
      out.push_back(static_cast<char>(0x80U | (unit & 0x3FU)));
    }
  }
  return out;
}

// The resource directory's own start, carried through the walk so the two
// size_t arguments of a lookup cannot be confused with each other.
struct resource_layout {
  std::size_t root = 0;
};

// One entry of a resource directory. `offset` is a file offset: a
// subdirectory's start when `is_directory`, else the data entry's start.

struct resource_dir_entry {
  bool named = false;
  std::uint32_t id = 0;
  std::string name;
  bool is_directory = false;
  std::size_t offset = 0;
};

bool read_dir_entry(std::span<const std::uint8_t> image,
                    resource_layout layout, std::size_t entry_offset,
                    resource_dir_entry& out) {
  const std::size_t root = layout.root;
  std::uint32_t name_field = 0;
  std::uint32_t offset_field = 0;
  if (!read_u32(image, entry_offset, name_field) ||
      !read_u32(image, entry_offset + 4U, offset_field)) {
    return false;
  }
  if ((name_field & 0x80000000U) != 0U) {
    const std::size_t name_offset = root + (name_field & 0x7FFFFFFFU);
    std::uint16_t chars = 0;
    if (!read_u16(image, name_offset, chars)) {
      return false;
    }
    out.named = true;
    out.name = utf16_to_utf8(image.subspan(name_offset + 2U), chars);
  } else {
    out.named = false;
    out.id = name_field;
  }
  out.is_directory = (offset_field & 0x80000000U) != 0U;
  out.offset = root + (offset_field & 0x7FFFFFFFU);
  return true;
}

bool read_dir(std::span<const std::uint8_t> image, resource_layout layout,
              std::size_t dir_offset, std::vector<resource_dir_entry>& out) {
  std::uint16_t named = 0;
  std::uint16_t ids = 0;
  if (!read_u16(image, dir_offset + 12U, named) ||
      !read_u16(image, dir_offset + 14U, ids)) {
    return false;
  }
  const std::uint32_t count = static_cast<std::uint32_t>(named) + ids;
  if (count > kMaxResourceEntries) {
    return false;
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    resource_dir_entry entry;
    if (!read_dir_entry(image, layout,
                        dir_offset + 16U + (static_cast<std::size_t>(i) * 8U),
                        entry)) {
      return false;
    }
    out.push_back(std::move(entry));
  }
  return true;
}

// A VS_VERSIONINFO node's byte range inside the RT_VERSION blob.
struct version_node_span {
  std::size_t offset = 0;
  std::size_t limit = 0;
};

// Walk one VS_VERSIONINFO node and record every StringTable entry. A leaf is
// a node with wType == 1 and a non-empty value, which is exactly the shape of
// the String entries; the containers above them carry no value.
bool read_version_node(std::span<const std::uint8_t> blob,
                       version_node_span node, std::size_t depth,
                       std::map<std::string, std::string>& out) {
  std::uint16_t length = 0;
  std::uint16_t value_length = 0;
  std::uint16_t value_type = 0;
  if (!read_u16(blob, node.offset, length) ||
      !read_u16(blob, node.offset + 2U, value_length) ||
      !read_u16(blob, node.offset + 4U, value_type)) {
    return false;
  }
  if (length < 6U) {
    return false;
  }
  std::size_t end = node.offset + length;
  if (end > node.limit) {
    end = node.limit;
  }
  std::size_t cursor = node.offset + 6U;
  const std::size_t key_start = cursor;
  while (cursor + 1U < end &&
         !(blob[cursor] == 0U && blob[cursor + 1U] == 0U)) {
    cursor += 2U;
  }
  const std::string key =
      utf16_to_utf8(blob.subspan(key_start), (cursor - key_start) / 2U);
  cursor = align4(cursor + 2U);
  if (cursor > blob.size()) {
    // The node is cut off by the end of the blob: align4 has taken the cursor
    // past it, and a subspan from there is undefined behaviour. Clamp it so the
    // value below reads nothing rather than past the buffer.
    cursor = blob.size();
  }
  const std::size_t value_bytes =
      (value_type == 1U) ? static_cast<std::size_t>(value_length) * 2U
                         : static_cast<std::size_t>(value_length);
  if (value_type == 1U && value_length > 1U) {
    out[key] = utf16_to_utf8(blob.subspan(cursor), value_length - 1U);
  }
  cursor = align4(cursor + value_bytes);
  if (depth >= kMaxVersionDepth) {
    return true;
  }
  while (cursor + 6U <= end) {
    std::uint16_t child_length = 0;
    if (!read_u16(blob, cursor, child_length) || child_length == 0U) {
      break;
    }
    version_node_span child;
    child.offset = cursor;
    child.limit = end;
    if (!read_version_node(blob, child, depth + 1U, out)) {
      return false;
    }
    cursor = align4(cursor + child_length);
  }
  return true;
}

}  // namespace

result<pe_image> pe_image::parse(std::span<const std::uint8_t> image) {
  if (image.size() < 0x40U) {
    return fail<pe_image>(errors::kPluginImageTruncated,
                          "file is smaller than a DOS header");
  }
  if (image[0] != static_cast<std::uint8_t>('M') ||
      image[1] != static_cast<std::uint8_t>('Z')) {
    return fail<pe_image>(errors::kPluginNotPeImage, "no MZ signature");
  }
  std::uint32_t nt_offset = 0;
  if (!read_u32(image, 0x3CU, nt_offset)) {
    return fail<pe_image>(errors::kPluginImageTruncated,
                          "e_lfanew is outside the file");
  }
  const std::size_t nt = nt_offset;
  if (nt > image.size() || image.size() - nt < 24U) {
    return fail<pe_image>(errors::kPluginImageTruncated,
                          "PE header offset is outside the file");
  }
  if (image[nt] != static_cast<std::uint8_t>('P') ||
      image[nt + 1U] != static_cast<std::uint8_t>('E') || image[nt + 2U] != 0U ||
      image[nt + 3U] != 0U) {
    return fail<pe_image>(errors::kPluginNotPeImage, "no PE signature");
  }
  pe_image parsed(image);
  std::uint16_t section_count = 0;
  std::uint16_t optional_size = 0;
  std::uint16_t characteristics = 0;
  if (!read_u16(image, nt + 4U, parsed.machine_) ||
      !read_u16(image, nt + 6U, section_count) ||
      !read_u16(image, nt + 20U, optional_size) ||
      !read_u16(image, nt + 22U, characteristics)) {
    return fail<pe_image>(errors::kPluginImageTruncated,
                          "COFF header runs past the file");
  }
  parsed.is_dll_ = (characteristics & 0x2000U) != 0U;
  const std::size_t optional = nt + 24U;
  std::uint16_t magic = 0;
  if (!read_u16(image, optional, magic)) {
    return fail<pe_image>(errors::kPluginImageTruncated,
                          "optional header runs past the file");
  }
  std::size_t directories = 0;
  if (magic == 0x10BU) {
    parsed.is_64_bit_ = false;
    directories = optional + 96U;
  } else if (magic == 0x20BU) {
    parsed.is_64_bit_ = true;
    directories = optional + 112U;
  } else {
    return fail<pe_image>(errors::kPluginImageUnsupported,
                          "optional header magic is neither PE32 nor PE32+");
  }
  if (!read_u32(image, directories, parsed.export_rva_) ||
      !read_u32(image, directories + 4U, parsed.export_size_) ||
      !read_u32(image, directories + 16U, parsed.resource_rva_) ||
      !read_u32(image, directories + 20U, parsed.resource_size_)) {
    return fail<pe_image>(errors::kPluginImageTruncated,
                          "data directory table runs past the file");
  }
  if (section_count > kMaxSections) {
    return fail<pe_image>(errors::kPluginImageUnsupported,
                          "section count is out of range");
  }
  const std::size_t table = optional + optional_size;
  for (std::uint16_t i = 0; i < section_count; ++i) {
    const std::size_t header = table + (static_cast<std::size_t>(i) * 40U);
    if (header > image.size() || image.size() - header < 40U) {
      return fail<pe_image>(errors::kPluginImageTruncated,
                            "section table runs past the file");
    }
    pe_section section;
    for (std::size_t j = 0; j < 8U; ++j) {
      const std::uint8_t c = image[header + j];
      if (c == 0U) {
        break;
      }
      section.name.push_back(static_cast<char>(c));
    }
    if (!read_u32(image, header + 8U, section.virtual_size) ||
        !read_u32(image, header + 12U, section.virtual_address) ||
        !read_u32(image, header + 16U, section.raw_size) ||
        !read_u32(image, header + 20U, section.raw_offset)) {
      return fail<pe_image>(errors::kPluginImageTruncated,
                            "section header runs past the file");
    }
    parsed.sections_.push_back(std::move(section));
  }
  return result<pe_image>::ok(std::move(parsed));
}

std::optional<std::size_t> pe_image::offset_for_rva(std::uint32_t rva) const {
  for (const pe_section& section : sections_) {
    if (rva < section.virtual_address) {
      continue;
    }
    const std::uint64_t delta =
        static_cast<std::uint64_t>(rva) - section.virtual_address;
    if (delta >= section.raw_size) {
      continue;
    }
    const std::uint64_t offset =
        static_cast<std::uint64_t>(section.raw_offset) + delta;
    if (offset >= image_.size()) {
      return std::nullopt;
    }
    return static_cast<std::size_t>(offset);
  }
  return std::nullopt;
}

result<std::string> pe_image::read_cstring(std::uint32_t rva) const {
  const std::optional<std::size_t> start = offset_for_rva(rva);
  if (!start.has_value()) {
    return fail<std::string>(errors::kPluginExportTableUnreadable,
                             "export name RVA is outside the image");
  }
  std::string out;
  for (std::size_t i = 0; i < kMaxNameLength; ++i) {
    const std::size_t at = start.value() + i;
    if (at >= image_.size()) {
      return fail<std::string>(errors::kPluginExportTableUnreadable,
                               "export name is not terminated inside the image");
    }
    if (image_[at] == 0U) {
      return result<std::string>::ok(std::move(out));
    }
    out.push_back(static_cast<char>(image_[at]));
  }
  return fail<std::string>(errors::kPluginExportTableUnreadable,
                           "export name is longer than any real symbol");
}

result<std::vector<export_entry>> pe_image::read_exports() const {
  std::vector<export_entry> out;
  if (export_rva_ == 0U) {
    return result<std::vector<export_entry>>::ok(std::move(out));
  }
  const std::optional<std::size_t> dir = offset_for_rva(export_rva_);
  if (!dir.has_value()) {
    return fail<std::vector<export_entry>>(
        errors::kPluginExportTableUnreadable,
        "export directory RVA is outside the image");
  }
  std::uint32_t base = 0;
  std::uint32_t function_count = 0;
  std::uint32_t name_count = 0;
  std::uint32_t functions_rva = 0;
  std::uint32_t names_rva = 0;
  std::uint32_t ordinals_rva = 0;
  if (!read_u32(image_, dir.value() + 16U, base) ||
      !read_u32(image_, dir.value() + 20U, function_count) ||
      !read_u32(image_, dir.value() + 24U, name_count) ||
      !read_u32(image_, dir.value() + 28U, functions_rva) ||
      !read_u32(image_, dir.value() + 32U, names_rva) ||
      !read_u32(image_, dir.value() + 36U, ordinals_rva)) {
    return fail<std::vector<export_entry>>(
        errors::kPluginExportTableUnreadable,
        "export directory runs past the image");
  }
  if (name_count > kMaxExports) {
    return fail<std::vector<export_entry>>(
        errors::kPluginExportTableUnreadable, "export name count is out of range");
  }
  const std::optional<std::size_t> names = offset_for_rva(names_rva);
  const std::optional<std::size_t> ordinals = offset_for_rva(ordinals_rva);
  const std::optional<std::size_t> functions = offset_for_rva(functions_rva);
  if (!names.has_value() || !ordinals.has_value() || !functions.has_value()) {
    return fail<std::vector<export_entry>>(
        errors::kPluginExportTableUnreadable,
        "an export table array is outside the image");
  }
  for (std::uint32_t i = 0; i < name_count; ++i) {
    const std::size_t index = static_cast<std::size_t>(i);
    std::uint32_t name_rva = 0;
    std::uint16_t ordinal_index = 0;
    if (!read_u32(image_, names.value() + (index * 4U), name_rva) ||
        !read_u16(image_, ordinals.value() + (index * 2U), ordinal_index)) {
      return fail<std::vector<export_entry>>(
          errors::kPluginExportTableUnreadable,
          "export name array runs past the image");
    }
    if (static_cast<std::uint32_t>(ordinal_index) >= function_count) {
      return fail<std::vector<export_entry>>(
          errors::kPluginExportTableUnreadable,
          "export ordinal index is outside the function table");
    }
    std::uint32_t function_rva = 0;
    if (!read_u32(image_,
                  functions.value() + (static_cast<std::size_t>(ordinal_index) * 4U),
                  function_rva)) {
      return fail<std::vector<export_entry>>(
          errors::kPluginExportTableUnreadable,
          "export function table runs past the image");
    }
    result<std::string> name = read_cstring(name_rva);
    if (!name.has_value()) {
      return fail<std::vector<export_entry>>(name.error().code, name.error().message);
    }
    export_entry entry;
    entry.name = std::move(name).take_value();
    entry.ordinal = base + static_cast<std::uint32_t>(ordinal_index);
    entry.rva = function_rva;
    out.push_back(std::move(entry));
  }
  return result<std::vector<export_entry>>::ok(std::move(out));
}

result<std::vector<resource_entry>> pe_image::read_resources() const {
  std::vector<resource_entry> out;
  if (resource_rva_ == 0U) {
    return result<std::vector<resource_entry>>::ok(std::move(out));
  }
  const std::optional<std::size_t> root_offset = offset_for_rva(resource_rva_);
  if (!root_offset.has_value()) {
    return fail<std::vector<resource_entry>>(
        errors::kPluginResourceTableUnreadable,
        "resource directory RVA is outside the image");
  }
  const std::size_t root = root_offset.value();
  const resource_layout layout{root};
  std::vector<resource_dir_entry> types;
  if (!read_dir(image_, layout, root, types)) {
    return fail<std::vector<resource_entry>>(
        errors::kPluginResourceTableUnreadable,
        "resource type directory does not parse");
  }
  for (const resource_dir_entry& type : types) {
    if (!type.is_directory) {
      continue;
    }
    std::vector<resource_dir_entry> names;
    if (!read_dir(image_, layout, type.offset, names)) {
      return fail<std::vector<resource_entry>>(
          errors::kPluginResourceTableUnreadable,
          "resource name directory does not parse");
    }
    for (const resource_dir_entry& name : names) {
      if (!name.is_directory) {
        continue;
      }
      std::vector<resource_dir_entry> languages;
      if (!read_dir(image_, layout, name.offset, languages)) {
        return fail<std::vector<resource_entry>>(
            errors::kPluginResourceTableUnreadable,
            "resource language directory does not parse");
      }
      for (const resource_dir_entry& language : languages) {
        if (language.is_directory) {
          continue;
        }
        resource_entry entry;
        entry.type_kind = type.named ? resource_name_kind::named
                                     : resource_name_kind::id;
        entry.type_id = type.id;
        entry.type_name = type.name;
        entry.name_kind = name.named ? resource_name_kind::named
                                     : resource_name_kind::id;
        entry.name_id = name.id;
        entry.name = name.name;
        entry.language = language.id;
        if (!read_u32(image_, language.offset, entry.rva) ||
            !read_u32(image_, language.offset + 4U, entry.size)) {
          return fail<std::vector<resource_entry>>(
              errors::kPluginResourceTableUnreadable,
              "resource data entry runs past the image");
        }
        out.push_back(std::move(entry));
      }
    }
  }
  return result<std::vector<resource_entry>>::ok(std::move(out));
}

result<std::vector<std::uint8_t>> pe_image::resource_bytes(
    const resource_entry& entry) const {
  const std::optional<std::size_t> start = offset_for_rva(entry.rva);
  if (!start.has_value()) {
    return fail<std::vector<std::uint8_t>>(
        errors::kPluginResourceTableUnreadable,
        "resource data RVA is outside the image");
  }
  const std::size_t begin = start.value();
  const std::size_t length = entry.size;
  if (begin > image_.size() || image_.size() - begin < length) {
    return fail<std::vector<std::uint8_t>>(
        errors::kPluginResourceTableUnreadable,
        "resource data runs past the end of the image");
  }
  return result<std::vector<std::uint8_t>>::ok(std::vector<std::uint8_t>(
      image_.begin() + static_cast<std::ptrdiff_t>(begin),
      image_.begin() + static_cast<std::ptrdiff_t>(begin + length)));
}

result<std::map<std::string, std::string>> pe_image::read_version_strings()
    const {
  std::map<std::string, std::string> out;
  result<std::vector<resource_entry>> resources = read_resources();
  if (!resources.has_value()) {
    return result<std::map<std::string, std::string>>::err(resources.error());
  }
  for (const resource_entry& entry : resources.value()) {
    if (entry.type_kind != resource_name_kind::id ||
        entry.type_id != kRtVersion) {
      continue;
    }
    result<std::vector<std::uint8_t>> blob = resource_bytes(entry);
    if (!blob.has_value()) {
      return result<std::map<std::string, std::string>>::err(blob.error());
    }
    const std::span<const std::uint8_t> bytes(blob.value());
    version_node_span node;
    node.offset = 0;
    node.limit = bytes.size();
    if (!read_version_node(bytes, node, 0U, out)) {
      return fail<std::map<std::string, std::string>>(
          errors::kPluginResourceTableUnreadable,
          "RT_VERSION resource does not parse");
    }
  }
  return result<std::map<std::string, std::string>>::ok(std::move(out));
}

}  // namespace qcore::plugin::aex::detail
