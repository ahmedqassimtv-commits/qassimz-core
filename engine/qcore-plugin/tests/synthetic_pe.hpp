// A minimal, structurally valid PE32+ image built in memory for the tests.
//
// The adapter's CI tests may not contain an Adobe binary in any form (ORDER 66
// section 8.3), so the structures the reader parses are built here instead:
// an export table, a resource directory with named and id-typed resources, an
// RT_VERSION resource and free-form string data. Nothing in this file is
// derived from an Adobe file; it is the Windows image format.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace qcore::plugin::aex::test {

namespace detail {

inline void put_u16(std::uint8_t* at, std::uint16_t value) {
  const auto wide = static_cast<std::uint32_t>(value);
  at[0] = static_cast<std::uint8_t>(wide & 0xFFU);
  at[1] = static_cast<std::uint8_t>((wide >> 8U) & 0xFFU);
}

inline void put_u32(std::uint8_t* at, std::uint32_t value) {
  for (std::size_t i = 0; i < 4U; ++i) {
    at[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 0xFFU);
  }
}

inline void put_u64(std::uint8_t* at, std::uint64_t value) {
  for (std::size_t i = 0; i < 8U; ++i) {
    at[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 0xFFU);
  }
}

inline std::size_t align(std::size_t value, std::size_t to) {
  return ((value + to - 1U) / to) * to;
}

}  // namespace detail

// One VS_VERSIONINFO node: a key, an optional value, and children.
inline std::vector<std::uint8_t> version_node(
    const std::string& key, std::uint16_t type, const std::string& value,
    const std::vector<std::vector<std::uint8_t>>& children) {
  std::vector<std::uint8_t> out(6U, 0U);
  for (const char c : key) {
    out.push_back(static_cast<std::uint8_t>(c));
    out.push_back(0U);
  }
  out.push_back(0U);
  out.push_back(0U);
  while (out.size() % 4U != 0U) {
    out.push_back(0U);
  }
  std::uint16_t value_length = 0;
  if (type == 1U) {
    for (const char c : value) {
      out.push_back(static_cast<std::uint8_t>(c));
      out.push_back(0U);
    }
    out.push_back(0U);
    out.push_back(0U);
    value_length = static_cast<std::uint16_t>(value.size() + 1U);
  } else {
    value_length = static_cast<std::uint16_t>(value.size());
    for (const char c : value) {
      out.push_back(static_cast<std::uint8_t>(c));
    }
  }
  while (out.size() % 4U != 0U) {
    out.push_back(0U);
  }
  for (const std::vector<std::uint8_t>& child : children) {
    out.insert(out.end(), child.begin(), child.end());
  }
  detail::put_u16(out.data() + (0U), static_cast<std::uint16_t>(out.size()));
  detail::put_u16(out.data() + (2U), value_length);
  detail::put_u16(out.data() + (4U), type);
  return out;
}

// An RT_VERSION blob with one StringTable holding the given pairs.
inline std::vector<std::uint8_t> make_version_resource(
    const std::map<std::string, std::string>& strings) {
  std::vector<std::vector<std::uint8_t>> entries;
  entries.reserve(strings.size());
  for (const auto& [key, value] : strings) {
    entries.push_back(version_node(key, 1U, value, {}));
  }
  const std::vector<std::uint8_t> table = version_node("040904b0", 1U, "", entries);
  const std::vector<std::uint8_t> file_info = version_node("StringFileInfo", 1U, "", {table});
  return version_node("VS_VERSION_INFO", 0U, "", {file_info});
}

// A PiPL property list: 'kind', 'name' and 'catg', nothing else.
inline std::vector<std::uint8_t> make_pipl(const std::string& kind,
                                           const std::string& name,
                                           const std::string& category,
                                           bool length_includes_header = false) {
  std::vector<std::uint8_t> out(8U, 0U);
  detail::put_u32(out.data() + (4U), 3U);
  const auto add_property = [&out, length_includes_header](
                                const std::string& key,
                                std::vector<std::uint8_t> data) {
    const std::size_t at = out.size();
    for (std::size_t i = 0; i < 8U; ++i) {
      out.push_back(0U);
    }
    for (std::size_t i = 0; i < 4U; ++i) {
      out[at + i] = static_cast<std::uint8_t>(key[i]);
    }
    const std::uint32_t size = static_cast<std::uint32_t>(
        data.size() + (length_includes_header ? 8U : 0U));
    detail::put_u32(out.data() + (at + 4U), size);
    out.insert(out.end(), data.begin(), data.end());
  };
  add_property("kind", std::vector<std::uint8_t>(kind.begin(), kind.end()));
  std::vector<std::uint8_t> name_data;
  name_data.push_back(static_cast<std::uint8_t>(name.size()));
  name_data.insert(name_data.end(), name.begin(), name.end());
  add_property("name", name_data);
  std::vector<std::uint8_t> category_data;
  category_data.push_back(static_cast<std::uint8_t>(category.size()));
  category_data.insert(category_data.end(), category.begin(), category.end());
  add_property("catg", category_data);
  return out;
}

class pe_builder {
 public:
  pe_builder& add_export(const std::string& name) {
    exports_.push_back(name);
    return *this;
  }

  pe_builder& add_data(std::span<const std::uint8_t> data) {
    data_.emplace_back(data.begin(), data.end());
    return *this;
  }

  pe_builder& add_data(const std::string& text) {
    std::vector<std::uint8_t> bytes(text.begin(), text.end());
    bytes.push_back(0U);
    return add_data(std::span<const std::uint8_t>(bytes));
  }

  pe_builder& add_named_resource(const std::string& type_name,
                                 std::vector<std::uint8_t> data) {
    resources_.push_back(resource{type_name, 0U, true, std::move(data)});
    return *this;
  }

  pe_builder& add_id_resource(std::uint32_t type_id,
                              std::vector<std::uint8_t> data,
                              std::uint32_t name_id = 1U) {
    resources_.push_back(resource{"", type_id, false, std::move(data), name_id});
    return *this;
  }

  std::vector<std::uint8_t> build() const;

 private:
  struct resource {
    std::string type_name;
    std::uint32_t type_id = 0;
    bool named = false;
    std::vector<std::uint8_t> data;
    std::uint32_t name_id = 1;
  };

  std::vector<std::string> exports_;
  std::vector<std::vector<std::uint8_t>> data_;
  std::vector<resource> resources_;
};

inline std::vector<std::uint8_t> pe_builder::build() const {
  constexpr std::uint32_t kSectionRva = 0x1000U;
  constexpr std::size_t kRawStart = 0x400U;
  std::vector<std::uint8_t> body;

  const auto append_zeros = [&body](std::size_t count) {
    const std::size_t at = body.size();
    body.resize(at + count, 0U);
    return at;
  };
  const auto append = [&body](std::span<const std::uint8_t> data) {
    while (body.size() % 4U != 0U) {
      body.push_back(0U);
    }
    const std::size_t at = body.size();
    body.insert(body.end(), data.begin(), data.end());
    return at;
  };
  const auto append_text = [&append](const std::string& text) {
    std::vector<std::uint8_t> bytes(text.begin(), text.end());
    bytes.push_back(0U);
    return append(std::span<const std::uint8_t>(bytes));
  };

  std::uint32_t export_dir_rva = 0;
  if (!exports_.empty()) {
    const std::size_t count = exports_.size();
    const std::size_t dir_at = append_zeros(40U);
    const std::size_t funcs_at = append_zeros(count * 4U);
    const std::size_t names_at = append_zeros(count * 4U);
    const std::size_t ords_at = append_zeros(count * 2U);
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t name_at = append_text(exports_[i]);
      detail::put_u32(body.data() + (names_at + (i * 4U)), kSectionRva + static_cast<std::uint32_t>(name_at));
      detail::put_u32(body.data() + (funcs_at + (i * 4U)), kSectionRva);
      detail::put_u16(body.data() + (ords_at + (i * 2U)), static_cast<std::uint16_t>(i));
    }
    const std::size_t dll_name_at = append_text("synthetic.aex");
    export_dir_rva = kSectionRva + static_cast<std::uint32_t>(dir_at);
    detail::put_u32(body.data() + (dir_at + 12U), kSectionRva + static_cast<std::uint32_t>(dll_name_at));
    detail::put_u32(body.data() + (dir_at + 16U), 1U);
    detail::put_u32(body.data() + (dir_at + 20U), static_cast<std::uint32_t>(count));
    detail::put_u32(body.data() + (dir_at + 24U), static_cast<std::uint32_t>(count));
    detail::put_u32(body.data() + (dir_at + 28U), kSectionRva + static_cast<std::uint32_t>(funcs_at));
    detail::put_u32(body.data() + (dir_at + 32U), kSectionRva + static_cast<std::uint32_t>(names_at));
    detail::put_u32(body.data() + (dir_at + 36U), kSectionRva + static_cast<std::uint32_t>(ords_at));
  }

  std::uint32_t resource_dir_rva = 0;
  std::uint32_t resource_dir_size = 0;
  if (!resources_.empty()) {
    const std::size_t count = resources_.size();
    const std::size_t tree_size = (16U + (8U * count)) + (24U * count) +
                                  (24U * count) + (16U * count);
    const std::size_t root_at = append_zeros(tree_size);
    resource_dir_rva = kSectionRva + static_cast<std::uint32_t>(root_at);
    std::vector<std::uint32_t> blob_rva(count, 0U);
    for (std::size_t i = 0; i < count; ++i) {
      blob_rva[i] = kSectionRva + static_cast<std::uint32_t>(
                                     append(resources_[i].data));
    }
    std::vector<std::uint32_t> type_name_rel(count, 0U);
    for (std::size_t i = 0; i < count; ++i) {
      if (!resources_[i].named) {
        continue;
      }
      std::vector<std::uint8_t> name;
      // A named resource type stores its name as a 16-bit character count
      // followed by UTF-16LE code units.
      name.push_back(static_cast<std::uint8_t>(resources_[i].type_name.size() & 0xFFU));
      name.push_back(0U);
      for (const char c : resources_[i].type_name) {
        name.push_back(static_cast<std::uint8_t>(c));
        name.push_back(0U);
      }
      type_name_rel[i] = static_cast<std::uint32_t>(append(name)) -
                         static_cast<std::uint32_t>(root_at);
    }
    std::size_t named_count = 0;
    for (const resource& item : resources_) {
      if (item.named) {
        ++named_count;
      }
    }
    detail::put_u16(body.data() + (root_at + 12U), static_cast<std::uint16_t>(named_count));
    detail::put_u16(body.data() + (root_at + 14U), static_cast<std::uint16_t>(count - named_count));
    std::size_t slot = 0;
    for (const bool want_named : {true, false}) {
      for (std::size_t i = 0; i < count; ++i) {
        if (resources_[i].named != want_named) {
          continue;
        }
        const std::size_t entry = root_at + 16U + (slot * 8U);
        const std::size_t type_dir = root_at + 16U + (8U * count) + (slot * 24U);
        const std::size_t name_dir = root_at + 16U + (8U * count) + (24U * count) +
                                     (slot * 24U);
        const std::size_t data_entry = root_at + 16U + (8U * count) +
                                       (48U * count) + (slot * 16U);
        const std::uint32_t type_field =
            want_named ? (0x80000000U | type_name_rel[i]) : resources_[i].type_id;
        detail::put_u32(body.data() + (entry), type_field);
        detail::put_u32(body.data() + (entry + 4U), 0x80000000U |
                            static_cast<std::uint32_t>(type_dir - root_at));
        detail::put_u16(body.data() + (type_dir + 14U), 1U);
        detail::put_u32(body.data() + (type_dir + 16U), resources_[i].name_id);
        detail::put_u32(body.data() + (type_dir + 20U), 0x80000000U |
                            static_cast<std::uint32_t>(name_dir - root_at));
        detail::put_u16(body.data() + (name_dir + 14U), 1U);
        detail::put_u32(body.data() + (name_dir + 16U), 0x409U);
        detail::put_u32(body.data() + (name_dir + 20U), static_cast<std::uint32_t>(data_entry - root_at));
        detail::put_u32(body.data() + (data_entry), blob_rva[i]);
        detail::put_u32(body.data() + (data_entry + 4U), static_cast<std::uint32_t>(resources_[i].data.size()));
        ++slot;
      }
    }
    resource_dir_size = static_cast<std::uint32_t>(body.size() - root_at);
  }

  for (const std::vector<std::uint8_t>& blob : data_) {
    append(std::span<const std::uint8_t>(blob));
  }

  const std::size_t raw_size = detail::align(body.size(), 0x200U);
  std::vector<std::uint8_t> image(kRawStart + raw_size, 0U);
  image[0] = static_cast<std::uint8_t>('M');
  image[1] = static_cast<std::uint8_t>('Z');
  detail::put_u32(image.data() + (0x3CU), 0x40U);
  image[0x40] = static_cast<std::uint8_t>('P');
  image[0x41] = static_cast<std::uint8_t>('E');
  detail::put_u16(image.data() + (0x44U), 0x8664U);
  detail::put_u16(image.data() + (0x46U), 1U);
  detail::put_u16(image.data() + (0x54U), 0xF0U);
  detail::put_u16(image.data() + (0x56U), 0x2022U);
  const std::size_t opt = 0x58U;
  detail::put_u16(image.data() + (opt), 0x20BU);
  detail::put_u32(image.data() + (opt + 20U), kSectionRva);
  detail::put_u64(image.data() + (opt + 24U), 0x180000000ULL);
  detail::put_u32(image.data() + (opt + 32U), 0x1000U);
  detail::put_u32(image.data() + (opt + 36U), 0x200U);
  detail::put_u16(image.data() + (opt + 40U), 6U);
  detail::put_u16(image.data() + (opt + 48U), 6U);
  detail::put_u32(image.data() + (opt + 56U), static_cast<std::uint32_t>(detail::align(kSectionRva + body.size(), 0x1000U)));
  detail::put_u32(image.data() + (opt + 60U), static_cast<std::uint32_t>(kRawStart));
  detail::put_u16(image.data() + (opt + 68U), 2U);
  detail::put_u32(image.data() + (opt + 108U), 16U);
  detail::put_u32(image.data() + (opt + 112U), export_dir_rva);
  detail::put_u32(image.data() + (opt + 116U), exports_.empty() ? 0U : 40U);
  detail::put_u32(image.data() + (opt + 128U), resource_dir_rva);
  detail::put_u32(image.data() + (opt + 132U), resource_dir_size);
  const std::size_t section = opt + 0xF0U;
  const std::string name = ".rdata";
  for (std::size_t i = 0; i < name.size(); ++i) {
    image[section + i] = static_cast<std::uint8_t>(name[i]);
  }
  detail::put_u32(image.data() + (section + 8U), static_cast<std::uint32_t>(body.size()));
  detail::put_u32(image.data() + (section + 12U), kSectionRva);
  detail::put_u32(image.data() + (section + 16U), static_cast<std::uint32_t>(raw_size));
  detail::put_u32(image.data() + (section + 20U), static_cast<std::uint32_t>(kRawStart));
  detail::put_u32(image.data() + (section + 36U), 0x40000040U);
  for (std::size_t i = 0; i < body.size(); ++i) {
    image[kRawStart + i] = body[i];
  }
  return image;
}

}  // namespace qcore::plugin::aex::test
