// Internal pinned-zlib implementation shared across qcore-image codecs.
#include "zlib_util.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"

namespace qcore::image::detail {

namespace {

struct deflate_options {
  int window_bits = 15;
  int level = Z_DEFAULT_COMPRESSION;
};

struct inflate_options {
  int window_bits = 15;
  std::size_t max_output = kMaxInflateBytes;
};

qcore::result<std::vector<std::uint8_t>> deflate_with_options(
    std::span<const std::uint8_t> input,
    deflate_options opts) {
  z_stream strm{};
  if (deflateInit2(&strm, opts.level, Z_DEFLATED, opts.window_bits, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kCompressionError, "zlib deflateInit2 failed", "image"));
  }
  std::vector<std::uint8_t> out(
      std::max<std::size_t>(64U, input.size() + (input.size() / 8U) + 64U));

  std::size_t in_offset = 0;
  std::size_t out_offset = 0;
  int rc = Z_OK;
  while (rc != Z_STREAM_END) {
    if (strm.avail_in == 0 && in_offset < input.size()) {
      const std::size_t remaining = input.size() - in_offset;
      const auto chunk = static_cast<uInt>(
          std::min<std::size_t>(remaining, std::size_t{0x40000000}));
      strm.next_in = const_cast<Bytef*>(
          reinterpret_cast<const Bytef*>(input.data() + in_offset));
      strm.avail_in = chunk;
      in_offset += chunk;
    }
    if (out_offset == out.size()) {
      out.resize(out.size() * 2U);
    }
    const std::size_t avail_out = out.size() - out_offset;
    const auto out_chunk = static_cast<uInt>(
        std::min<std::size_t>(avail_out, std::size_t{0x40000000}));
    strm.next_out = reinterpret_cast<Bytef*>(out.data() + out_offset);
    strm.avail_out = out_chunk;
    const int flush = (in_offset == input.size()) ? Z_FINISH : Z_NO_FLUSH;
    rc = deflate(&strm, flush);
    out_offset += static_cast<std::size_t>(out_chunk - strm.avail_out);
    if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
      deflateEnd(&strm);
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kCompressionError, "zlib deflate failed", "image"));
    }
  }
  deflateEnd(&strm);
  out.resize(out_offset);
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

qcore::result<std::vector<std::uint8_t>> inflate_with_options(
    std::span<const std::uint8_t> input,
    inflate_options opts) {
  z_stream strm{};
  if (inflateInit2(&strm, opts.window_bits) != Z_OK) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kCompressionError, "zlib inflateInit2 failed", "image"));
  }
  std::vector<std::uint8_t> out;
  std::vector<std::uint8_t> chunk_buf(16384U);
  std::size_t in_offset = 0;
  int rc = Z_OK;
  while (rc != Z_STREAM_END) {
    if (strm.avail_in == 0 && in_offset < input.size()) {
      const std::size_t remaining = input.size() - in_offset;
      const auto chunk = static_cast<uInt>(
          std::min<std::size_t>(remaining, std::size_t{0x40000000}));
      strm.next_in = const_cast<Bytef*>(
          reinterpret_cast<const Bytef*>(input.data() + in_offset));
      strm.avail_in = chunk;
      in_offset += chunk;
    }
    strm.next_out = reinterpret_cast<Bytef*>(chunk_buf.data());
    strm.avail_out = static_cast<uInt>(chunk_buf.size());
    rc = inflate(&strm, Z_NO_FLUSH);
    const std::size_t produced = chunk_buf.size() - strm.avail_out;
    if (out.size() + produced > opts.max_output) {
      inflateEnd(&strm);
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kLimitExceeded, "decompressed stream exceeds safety limit",
          "image"));
    }
    out.insert(out.end(), chunk_buf.begin(),
               chunk_buf.begin() + static_cast<std::ptrdiff_t>(produced));
    if (rc == Z_STREAM_END) {
      break;
    }
    if (rc == Z_BUF_ERROR && strm.avail_in == 0 && in_offset == input.size()) {
      inflateEnd(&strm);
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kCompressionError, "truncated compressed stream", "image"));
    }
    if (rc != Z_OK && rc != Z_BUF_ERROR) {
      inflateEnd(&strm);
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kCompressionError, "zlib inflate failed", "image"));
    }
  }
  inflateEnd(&strm);
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace

qcore::result<std::vector<std::uint8_t>> zlib_compress(
    std::span<const std::uint8_t> input) {
  return deflate_with_options(input, deflate_options{15, Z_DEFAULT_COMPRESSION});
}

qcore::result<std::vector<std::uint8_t>> zlib_decompress(
    std::span<const std::uint8_t> input,
    std::size_t max_output) {
  return inflate_with_options(input, inflate_options{15, max_output});
}

qcore::result<std::vector<std::uint8_t>> raw_deflate(
    std::span<const std::uint8_t> input) {
  return deflate_with_options(input, deflate_options{-15, Z_DEFAULT_COMPRESSION});
}

qcore::result<std::vector<std::uint8_t>> raw_inflate(
    std::span<const std::uint8_t> input,
    std::size_t max_output) {
  return inflate_with_options(input, inflate_options{-15, max_output});
}

qcore::result<std::vector<std::uint8_t>> gzip_compress(
    std::span<const std::uint8_t> input) {
  return deflate_with_options(input,
                              deflate_options{15 + 16, Z_DEFAULT_COMPRESSION});
}

qcore::result<std::vector<std::uint8_t>> gzip_decompress(
    std::span<const std::uint8_t> input,
    std::size_t max_output) {
  return inflate_with_options(input, inflate_options{15 + 16, max_output});
}

std::uint32_t compute_crc32(std::span<const std::uint8_t> data) {
  return static_cast<std::uint32_t>(
      crc32(0U, reinterpret_cast<const Bytef*>(data.data()),
            static_cast<uInt>(data.size())));
}

}  // namespace qcore::image::detail
