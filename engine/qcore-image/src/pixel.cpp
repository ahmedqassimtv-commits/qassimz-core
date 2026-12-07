// qcore::image pixel formats and conversion (ORDER 55 Part 2,
// rules 33-34). Portable implementation; see pixel.hpp for the fixed
// conversion semantics this file implements.
#include "qcore/image/pixel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>

#include "detail/pixel_access.hpp"
#include "qcore/image/errors.hpp"

namespace qcore::image {

std::uint32_t channels(pixel_format format) noexcept {
  switch (format) {
    case pixel_format::gray8_unorm:
    case pixel_format::gray16_unorm:
      return 1;
    case pixel_format::rgba8_unorm_premul:
    case pixel_format::rgba8_unorm_straight:
    case pixel_format::rgba16_unorm_premul:
    case pixel_format::rgba16_unorm_straight:
    case pixel_format::rgba32_float_premul:
      return 4;
  }
  return 4;
}

std::uint32_t bytes_per_pixel(pixel_format format) noexcept {
  switch (format) {
    case pixel_format::rgba8_unorm_premul:
    case pixel_format::rgba8_unorm_straight:
      return 4;
    case pixel_format::rgba16_unorm_premul:
    case pixel_format::rgba16_unorm_straight:
      return 8;
    case pixel_format::rgba32_float_premul:
      return 16;
    case pixel_format::gray8_unorm:
      return 1;
    case pixel_format::gray16_unorm:
      return 2;
  }
  return 4;
}

channel_kind channel_kind_of(pixel_format format) noexcept {
  switch (format) {
    case pixel_format::rgba8_unorm_premul:
    case pixel_format::rgba8_unorm_straight:
    case pixel_format::gray8_unorm:
      return channel_kind::unorm8;
    case pixel_format::rgba16_unorm_premul:
    case pixel_format::rgba16_unorm_straight:
    case pixel_format::gray16_unorm:
      return channel_kind::unorm16;
    case pixel_format::rgba32_float_premul:
      return channel_kind::float32;
  }
  return channel_kind::unorm8;
}

bool is_premultiplied(pixel_format format) noexcept {
  switch (format) {
    case pixel_format::rgba8_unorm_premul:
    case pixel_format::rgba16_unorm_premul:
    case pixel_format::rgba32_float_premul:
      return true;
    case pixel_format::rgba8_unorm_straight:
    case pixel_format::rgba16_unorm_straight:
    case pixel_format::gray8_unorm:
    case pixel_format::gray16_unorm:
      return false;
  }
  return false;
}

bool has_alpha(pixel_format format) noexcept {
  return channels(format) == 4;
}

std::string_view format_name(pixel_format format) noexcept {
  switch (format) {
    case pixel_format::rgba8_unorm_premul:
      return "rgba8_unorm_premul";
    case pixel_format::rgba8_unorm_straight:
      return "rgba8_unorm_straight";
    case pixel_format::rgba16_unorm_premul:
      return "rgba16_unorm_premul";
    case pixel_format::rgba16_unorm_straight:
      return "rgba16_unorm_straight";
    case pixel_format::rgba32_float_premul:
      return "rgba32_float_premul";
    case pixel_format::gray8_unorm:
      return "gray8_unorm";
    case pixel_format::gray16_unorm:
      return "gray16_unorm";
  }
  return "unknown";
}

namespace {

using detail::max_for;
using detail::premultiply_unorm;
using detail::read_straight_pixel;
using detail::read_unorm_pixel;
using detail::straight_pixel;
using detail::unorm_pixel;
using detail::write_f32_le;
using detail::write_unorm_pixel;

error image_error(int code, std::string message) {
  return make_error(code, std::move(message), errors::kCategory);
}

std::string dimensions_text(image_dimensions dimensions) {
  return std::to_string(dimensions.width) + "x" +
         std::to_string(dimensions.height);
}

// Checked width * height * bytes_per_pixel. The multiplication runs
// in 64 bits (ORDER 55 rule 38 names this overflow for decoders; the
// buffer factory applies the same discipline) and the result must fit
// in std::size_t before any allocation is attempted.
result<std::size_t> checked_byte_count(pixel_format format,
                                       image_dimensions dimensions) {
  if (dimensions.width == 0 || dimensions.height == 0) {
    return result<std::size_t>::err(image_error(
        errors::kImageInvalidDimensions,
        "image dimensions must be non-zero (got " +
            dimensions_text(dimensions) + ")"));
  }
  const std::uint64_t pixels = static_cast<std::uint64_t>(dimensions.width) *
                               static_cast<std::uint64_t>(dimensions.height);
  const std::uint64_t bytes =
      pixels * static_cast<std::uint64_t>(bytes_per_pixel(format));
  if (bytes > static_cast<std::uint64_t>(
                  std::numeric_limits<std::size_t>::max())) {
    return result<std::size_t>::err(image_error(
        errors::kImageInvalidDimensions,
        "image byte count overflows size_t for " +
            dimensions_text(dimensions) + " " +
            std::string(format_name(format))));
  }
  return result<std::size_t>::ok(static_cast<std::size_t>(bytes));
}

result<std::vector<std::byte>> allocate_bytes(std::size_t count) {
  try {
    return result<std::vector<std::byte>>::ok(
        std::vector<std::byte>(count));
  } catch (const std::bad_alloc&) {
    return result<std::vector<std::byte>>::err(image_error(
        errors::kImageAllocationFailed,
        "pixel buffer allocation failed for " + std::to_string(count) +
            " bytes"));
  } catch (const std::length_error&) {
    return result<std::vector<std::byte>>::err(image_error(
        errors::kImageAllocationFailed,
        "pixel buffer size is not allocatable: " + std::to_string(count) +
            " bytes"));
  }
}

std::uint32_t depth_convert_unorm(std::uint32_t value, channel_kind from,
                                  channel_kind to) noexcept {
  if (from == to) {
    return value;
  }
  if (from == channel_kind::unorm8) {
    return value * 257U;
  }
  // 16-to-8 with rounding (rule 34): round(value * 255 / 65535).
  const std::uint64_t numerator =
      2ULL * static_cast<std::uint64_t>(value) * 255ULL + 65535ULL;
  return static_cast<std::uint32_t>(numerator / 131070ULL);
}

std::uint32_t luma_unorm(std::uint32_t r, std::uint32_t g,
                         std::uint32_t b) noexcept {
  // Rec. 709 luma in integer form: (2126R + 7152G + 722B) / 10000,
  // rounded. The coefficients sum to 10000, so gray round-trips.
  const std::uint64_t sum = 2126ULL * static_cast<std::uint64_t>(r) +
                            7152ULL * static_cast<std::uint64_t>(g) +
                            722ULL * static_cast<std::uint64_t>(b);
  return static_cast<std::uint32_t>((sum + 5000ULL) / 10000ULL);
}

// 4x4 Bayer ordered-dither matrix, values 0..15.
constexpr std::array<std::array<std::uint32_t, 4>, 4> kBayer4 = {{
    {{0, 8, 2, 10}},
    {{12, 4, 14, 6}},
    {{3, 11, 1, 9}},
    {{15, 7, 13, 5}},
}};

struct pixel_position {
  std::uint32_t x = 0;
  std::uint32_t y = 0;
};

// Depth-converts one straight channel, applying the Bayer dither
// when the caller opted in and the conversion reduces 16 bits to 8.
std::uint32_t depth_convert_dithered(std::uint32_t value, channel_kind from,
                                     channel_kind to, bool dither,
                                     pixel_position position) noexcept {
  if (!dither || from != channel_kind::unorm16 ||
      to != channel_kind::unorm8) {
    return depth_convert_unorm(value, from, to);
  }
  const double scaled = static_cast<double>(value) * 255.0 / 65535.0;
  const double bayer =
      static_cast<double>(kBayer4[position.y % 4][position.x % 4]);
  const double dithered = scaled + (bayer + 0.5) / 16.0 - 0.5;
  const double clamped = std::clamp(dithered, 0.0, 255.0);
  return static_cast<std::uint32_t>(std::floor(clamped + 0.5));
}

result<pixel_buffer> convert_unorm(const pixel_buffer& source,
                                   pixel_format destination,
                                   const convert_options& options) {
  auto created = pixel_buffer::create(destination, source.dimensions());
  if (!created.has_value()) {
    return created;
  }
  pixel_buffer output = std::move(created).take_value();
  const channel_kind from = channel_kind_of(source.format());
  const channel_kind to = channel_kind_of(destination);
  const std::uint32_t destination_max = max_for(to);
  const std::span<const std::byte> source_bytes = source.bytes();
  const std::span<std::byte> output_bytes = output.mutable_bytes();
  const std::uint32_t width = source.width();
  const std::uint32_t height = source.height();
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::size_t index =
          static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
          static_cast<std::size_t>(x);
      unorm_pixel pixel =
          read_unorm_pixel(source_bytes, source.format(), index);
      const pixel_position position{x, y};
      pixel.r = depth_convert_dithered(pixel.r, from, to, options.dither,
                                       position);
      pixel.g = depth_convert_dithered(pixel.g, from, to, options.dither,
                                       position);
      pixel.b = depth_convert_dithered(pixel.b, from, to, options.dither,
                                       position);
      pixel.a = depth_convert_dithered(pixel.a, from, to, options.dither,
                                       position);
      if (!has_alpha(destination)) {
        const std::uint32_t gray = luma_unorm(pixel.r, pixel.g, pixel.b);
        pixel = unorm_pixel{gray, gray, gray, destination_max};
      } else if (is_premultiplied(destination)) {
        pixel.r = premultiply_unorm(pixel.r, pixel.a, destination_max);
        pixel.g = premultiply_unorm(pixel.g, pixel.a, destination_max);
        pixel.b = premultiply_unorm(pixel.b, pixel.a, destination_max);
      }
      write_unorm_pixel(output_bytes, destination, index, pixel);
    }
  }
  return result<pixel_buffer>::ok(std::move(output));
}

std::uint32_t quantize_dithered(double value, channel_kind to, bool dither,
                                pixel_position position) noexcept {
  if (!dither || to != channel_kind::unorm8) {
    return detail::quantize_unorm(value, to);
  }
  const double bayer =
      static_cast<double>(kBayer4[position.y % 4][position.x % 4]);
  double scaled = detail::clamp01(value) * 255.0;
  scaled += (bayer + 0.5) / 16.0 - 0.5;
  scaled = std::clamp(scaled, 0.0, 255.0);
  return static_cast<std::uint32_t>(std::floor(scaled + 0.5));
}

result<pixel_buffer> convert_with_float(const pixel_buffer& source,
                                        pixel_format destination,
                                        const convert_options& options) {
  auto created = pixel_buffer::create(destination, source.dimensions());
  if (!created.has_value()) {
    return created;
  }
  pixel_buffer output = std::move(created).take_value();
  const std::span<std::byte> output_bytes = output.mutable_bytes();
  const std::uint32_t width = source.width();
  const std::uint32_t height = source.height();
  const bool destination_float =
      channel_kind_of(destination) == channel_kind::float32;
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::size_t index =
          static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
          static_cast<std::size_t>(x);
      const straight_pixel pixel = read_straight_pixel(source, index);
      if (destination_float) {
        // The one float format is premultiplied (rule 33).
        const std::size_t offset = index * 16U;
        write_f32_le(output_bytes,
                     detail::f32_write{offset,
                                       static_cast<float>(pixel.r *
                                                          pixel.a)});
        write_f32_le(output_bytes,
                     detail::f32_write{offset + 4,
                                       static_cast<float>(pixel.g *
                                                          pixel.a)});
        write_f32_le(output_bytes,
                     detail::f32_write{offset + 8,
                                       static_cast<float>(pixel.b *
                                                          pixel.a)});
        write_f32_le(output_bytes,
                     detail::f32_write{offset + 12,
                                       static_cast<float>(pixel.a)});
        continue;
      }
      const channel_kind to = channel_kind_of(destination);
      const pixel_position position{x, y};
      unorm_pixel quantized{};
      quantized.r = quantize_dithered(pixel.r, to, options.dither, position);
      quantized.g = quantize_dithered(pixel.g, to, options.dither, position);
      quantized.b = quantize_dithered(pixel.b, to, options.dither, position);
      quantized.a = quantize_dithered(pixel.a, to, options.dither, position);
      if (!has_alpha(destination)) {
        const double gray = 0.2126 * pixel.r + 0.7152 * pixel.g +
                            0.0722 * pixel.b;
        const std::uint32_t gray_value =
            quantize_dithered(gray, to, options.dither, position);
        quantized =
            unorm_pixel{gray_value, gray_value, gray_value, max_for(to)};
      } else if (is_premultiplied(destination)) {
        const std::uint32_t max_value = max_for(to);
        quantized.r = premultiply_unorm(quantized.r, quantized.a, max_value);
        quantized.g = premultiply_unorm(quantized.g, quantized.a, max_value);
        quantized.b = premultiply_unorm(quantized.b, quantized.a, max_value);
      }
      write_unorm_pixel(output_bytes, destination, index, quantized);
    }
  }
  return result<pixel_buffer>::ok(std::move(output));
}

}  // namespace

pixel_buffer::pixel_buffer(pixel_format format, image_dimensions dimensions,
                           std::size_t stride_bytes,
                           std::vector<std::byte> storage)
    : format_(format),
      dimensions_(dimensions),
      stride_bytes_(stride_bytes),
      storage_(std::move(storage)) {}

result<pixel_buffer> pixel_buffer::create(pixel_format format,
                                          image_dimensions dimensions) {
  auto count = checked_byte_count(format, dimensions);
  if (!count.has_value()) {
    return result<pixel_buffer>::err(count.error());
  }
  auto storage = allocate_bytes(count.value());
  if (!storage.has_value()) {
    return result<pixel_buffer>::err(storage.error());
  }
  const std::size_t stride = static_cast<std::size_t>(dimensions.width) *
                             static_cast<std::size_t>(bytes_per_pixel(format));
  return result<pixel_buffer>::ok(pixel_buffer(
      format, dimensions, stride, std::move(storage).take_value()));
}

result<pixel_buffer> pixel_buffer::from_bytes(
    pixel_format format, image_dimensions dimensions,
    std::span<const std::byte> bytes) {
  auto count = checked_byte_count(format, dimensions);
  if (!count.has_value()) {
    return result<pixel_buffer>::err(count.error());
  }
  if (bytes.size() != count.value()) {
    return result<pixel_buffer>::err(image_error(
        errors::kImageBufferSizeMismatch,
        "pixel byte count " + std::to_string(bytes.size()) +
            " does not match " + dimensions_text(dimensions) + " " +
            std::string(format_name(format)) + " (" +
            std::to_string(count.value()) + " bytes expected)"));
  }
  auto created = create(format, dimensions);
  if (!created.has_value()) {
    return created;
  }
  pixel_buffer output = std::move(created).take_value();
  std::memcpy(output.storage_.data(), bytes.data(), bytes.size());
  return result<pixel_buffer>::ok(std::move(output));
}

bool pixel_buffer::operator==(const pixel_buffer& other) const {
  return format_ == other.format_ && dimensions_ == other.dimensions_ &&
         storage_ == other.storage_;
}

result<pixel_buffer> convert(const pixel_buffer& source,
                             pixel_format destination) {
  return convert(source, destination, convert_options{});
}

result<pixel_buffer> convert(const pixel_buffer& source,
                             pixel_format destination,
                             const convert_options& options) {
  if (source.format() == destination) {
    // Bit-exact copy: no unpremultiply/repremultiply round trip, no
    // dither. This is the format-level half of rule 37b's identity
    // property.
    return pixel_buffer::from_bytes(destination, source.dimensions(),
                                    source.bytes());
  }
  const bool source_float =
      channel_kind_of(source.format()) == channel_kind::float32;
  const bool destination_float =
      channel_kind_of(destination) == channel_kind::float32;
  if (!source_float && !destination_float) {
    return convert_unorm(source, destination, options);
  }
  return convert_with_float(source, destination, options);
}

}  // namespace qcore::image
