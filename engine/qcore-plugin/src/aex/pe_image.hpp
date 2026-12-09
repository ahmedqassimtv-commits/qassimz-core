// Bounds-checked reader for the PE structures the adapter needs.
//
// Internal to qcore-plugin (engine/<lib>/src is not on a consumer's include
// path, docs/ENGINE_API.md section 1). Nothing here is Adobe-specific: these
// are the documented Windows image structures, read from bytes on disk.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qcore/plugin/aex/module.hpp"
#include "qcore/result.hpp"

namespace qcore::plugin::aex::detail {

struct pe_section {
  std::string name;
  std::uint32_t virtual_address = 0;
  std::uint32_t virtual_size = 0;
  std::uint32_t raw_offset = 0;
  std::uint32_t raw_size = 0;
};

// A parsed header view over one image. Every accessor re-checks its own
// bounds against the image it was built from, so a corrupt file produces an
// error, never a read outside the buffer.
class pe_image {
 public:
  static result<pe_image> parse(std::span<const std::uint8_t> image);

  [[nodiscard]] bool is_64_bit() const { return is_64_bit_; }
  [[nodiscard]] std::uint16_t machine() const { return machine_; }
  [[nodiscard]] bool is_dll() const { return is_dll_; }
  [[nodiscard]] std::size_t size() const { return image_.size(); }
  [[nodiscard]] bool has_resources() const { return resource_rva_ != 0U; }

  [[nodiscard]] result<std::vector<export_entry>> read_exports() const;
  [[nodiscard]] result<std::vector<resource_entry>> read_resources() const;
  [[nodiscard]] result<std::vector<std::uint8_t>> resource_bytes(
      const resource_entry& entry) const;
  [[nodiscard]] result<std::map<std::string, std::string>> read_version_strings()
      const;

 private:
  explicit pe_image(std::span<const std::uint8_t> image) : image_(image) {}

  [[nodiscard]] std::optional<std::size_t> offset_for_rva(std::uint32_t rva) const;
  [[nodiscard]] result<std::string> read_cstring(std::uint32_t rva) const;

  std::span<const std::uint8_t> image_{};
  bool is_64_bit_ = false;
  std::uint16_t machine_ = 0;
  bool is_dll_ = false;
  std::vector<pe_section> sections_;
  std::uint32_t export_rva_ = 0;
  std::uint32_t export_size_ = 0;
  std::uint32_t resource_rva_ = 0;
  std::uint32_t resource_size_ = 0;
};

}  // namespace qcore::plugin::aex::detail
