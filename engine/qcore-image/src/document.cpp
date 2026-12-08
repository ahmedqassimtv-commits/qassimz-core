// qcore::image::document implementation (ORDER 56 Commit 1).
#include "qcore/image/document.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"

namespace qcore::image {

namespace {

constexpr std::uint32_t kMaxDimension = 300000U;

std::size_t count_layers_recursive(const std::vector<layer>& list) {
  std::size_t total = 0;
  for (const auto& item : list) {
    ++total;
    total += count_layers_recursive(item.children);
  }
  return total;
}

layer* find_layer_recursive(std::vector<layer>& list, std::string_view name) {
  for (auto& item : list) {
    if (item.name == name) {
      return &item;
    }
    if (layer* nested = find_layer_recursive(item.children, name);
        nested != nullptr) {
      return nested;
    }
  }
  return nullptr;
}

const layer* find_layer_recursive_const(const std::vector<layer>& list,
                                        std::string_view name) {
  for (const auto& item : list) {
    if (item.name == name) {
      return &item;
    }
    if (const layer* nested = find_layer_recursive_const(item.children, name);
        nested != nullptr) {
      return nested;
    }
  }
  return nullptr;
}

qcore::result<void> validate_layer_recursive(const layer& item,
                                             bit_depth depth,
                                             std::uint32_t nesting) {
  if (nesting > 64U) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kLimitExceeded, "layer group nesting exceeds limit", "image"));
  }
  if (item.kind == layer_kind::raster && !item.pixels.empty()) {
    if (item.width == 0 || item.height == 0 || item.channel_count == 0) {
      return qcore::result<void>::err(qcore::make_error(
          errors::kInvalidDocument,
          "raster layer has pixels but zero dimension or channel count",
          "image"));
    }
    const std::size_t sample_bytes = bytes_per_sample(depth);
    const std::uint64_t expected =
        static_cast<std::uint64_t>(item.width) *
        static_cast<std::uint64_t>(item.height) *
        static_cast<std::uint64_t>(item.channel_count) *
        static_cast<std::uint64_t>(sample_bytes);
    if (expected != static_cast<std::uint64_t>(item.pixels.size())) {
      return qcore::result<void>::err(qcore::make_error(
          errors::kInvalidDocument,
          "raster layer pixel buffer size does not match dimensions", "image"));
    }
  }
  if (item.mask.has_value() && !item.mask->pixels.empty()) {
    const std::size_t sample_bytes = bytes_per_sample(depth);
    const std::uint64_t expected =
        static_cast<std::uint64_t>(item.mask->width) *
        static_cast<std::uint64_t>(item.mask->height) *
        static_cast<std::uint64_t>(sample_bytes);
    if (expected != static_cast<std::uint64_t>(item.mask->pixels.size())) {
      return qcore::result<void>::err(qcore::make_error(
          errors::kInvalidDocument,
          "layer mask pixel buffer size does not match dimensions", "image"));
    }
  }
  for (const auto& child : item.children) {
    auto res = validate_layer_recursive(child, depth, nesting + 1U);
    if (!res.has_value()) {
      return res;
    }
  }
  return qcore::result<void>::ok();
}

}  // namespace

void image_document::mark_read_only(std::string warning) {
  read_only = true;
  if (read_only_warning.empty()) {
    read_only_warning = std::move(warning);
  } else if (!warning.empty()) {
    read_only_warning.append("; ");
    read_only_warning.append(warning);
  }
}

void image_document::add_preserved_block(preserved_block block) {
  preserved_blocks.push_back(std::move(block));
}

std::size_t image_document::total_layer_count() const {
  return count_layers_recursive(layers);
}

layer* image_document::find_layer_by_name(std::string_view name) {
  return find_layer_recursive(layers, name);
}

const layer* image_document::find_layer_by_name(std::string_view name) const {
  return find_layer_recursive_const(layers, name);
}

std::uint32_t base_channel_count(color_mode mode) {
  switch (mode) {
    case color_mode::grayscale:
      return 1U;
    case color_mode::rgb:
    case color_mode::lab:
      return 3U;
    case color_mode::cmyk:
      return 4U;
  }
  return 3U;
}

std::uint32_t channel_count_for(color_mode mode, bool has_alpha) {
  return base_channel_count(mode) + (has_alpha ? 1U : 0U);
}

std::size_t bytes_per_sample(bit_depth depth) {
  switch (depth) {
    case bit_depth::bits8:
      return 1U;
    case bit_depth::bits16:
      return 2U;
    case bit_depth::bits32:
      return 4U;
  }
  return 1U;
}

std::string_view format_name(format_id id) {
  switch (id) {
    case format_id::unknown:
      return "unknown";
    case format_id::png:
      return "png";
    case format_id::jpeg:
      return "jpeg";
    case format_id::psd:
      return "psd";
    case format_id::psb:
      return "psb";
    case format_id::tiff:
      return "tiff";
    case format_id::ora:
      return "ora";
    case format_id::pdn:
      return "pdn";
    case format_id::kra:
      return "kra";
    case format_id::xcf:
      return "xcf";
    case format_id::svg:
      return "svg";
    case format_id::pdf:
      return "pdf";
    case format_id::eps:
      return "eps";
    case format_id::ai:
      return "ai";
    case format_id::indd:
      return "indd";
    case format_id::raw_dng:
      return "dng";
    case format_id::raw_cr2:
      return "cr2";
    case format_id::raw_nef:
      return "nef";
    case format_id::raw_arw:
      return "arw";
    case format_id::webp:
        return "webp";
  }
  return "unknown";
}

qcore::result<void> validate_document(const image_document& doc) {
  if (doc.width == 0 || doc.height == 0 || doc.width > kMaxDimension ||
      doc.height > kMaxDimension) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kInvalidDocument, "document dimensions out of range", "image"));
  }
  for (const auto& item : doc.layers) {
    auto res = validate_layer_recursive(item, doc.depth, 0U);
    if (!res.has_value()) {
      return res;
    }
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::image
