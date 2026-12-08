// SPDX-License-Identifier: Proprietary
// qcore-image: VP8L lossless decoder (RFC 9649 section 3).
//
// Implements the full VP8L bitstream: canonical Huffman codes (simple and
// normal forms), meta prefix codes, the color cache, LZ77 backward
// references with plane-code distances, and the four transforms
// (predictor, cross-color, subtract-green, color-index). Declared
// dimensions pass the shared refuse-before-allocation gate before the
// output buffer is allocated, and every bitstream read past the end of
// the input is kImageTruncatedFile.
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "limits.hpp"
#include "qcore/error.hpp"
#include "qcore/image/errors.hpp"
#include "webp.hpp"

namespace qcore::image::detail {
namespace {

error truncated_error() {
    return make_error(errors::kImageTruncatedFile, "WebP lossless bitstream ends early", "image");
}

error invalid_error(const char* message) {
    return make_error(errors::kImageDecodeFailed, message, "image");
}

// LSB-first bit reader over the VP8L bitstream (RFC 9649 section 3.3).
class bit_reader {
public:
    explicit bit_reader(std::span<const std::uint8_t> data) : data_(data) {}

    result<std::uint32_t> read(int bits) {
        while (bit_count_ < bits) {
            if (pos_ >= data_.size()) {
                return result<std::uint32_t>::err(truncated_error());
            }
            buffer_ |= static_cast<std::uint64_t>(data_[pos_++]) << bit_count_;
            bit_count_ += 8;
        }
        const auto value = static_cast<std::uint32_t>(buffer_ & ((1u << bits) - 1u));
        buffer_ >>= bits;
        bit_count_ -= bits;
        return result<std::uint32_t>::ok(value);
    }

private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
    std::uint64_t buffer_ = 0;
    int bit_count_ = 0;
};

// Canonical Huffman code decoded by first-code arithmetic (RFC 9649
// section 3.7.2). A code with a single symbol consumes no bits, matching
// the reference decoder's trivial-code handling.
class huffman_code {
public:
    static result<huffman_code> from_lengths(std::span<const std::uint8_t> lengths) {
        huffman_code code;
        std::array<int, 16> counts{};
        int symbols = 0;
        int single_symbol = -1;
        for (std::size_t i = 0; i < lengths.size(); ++i) {
            const int len = lengths[i];
            if (len < 0 || len > 15) {
                return result<huffman_code>::err(invalid_error("VP8L Huffman code length out of range"));
            }
            if (len > 0) {
                counts[static_cast<std::size_t>(len)] += 1;
                symbols += 1;
                single_symbol = static_cast<int>(i);
            }
        }
        if (symbols == 0) {
            return result<huffman_code>::err(invalid_error("VP8L Huffman code has no symbols"));
        }
        if (symbols == 1) {
            code.single_symbol_ = single_symbol;
            return result<huffman_code>::ok(code);
        }
        // Oversubscription check: the Kraft sum must not exceed 1.
        int left = 1;
        for (int len = 1; len <= 15; ++len) {
            left <<= 1;
            left -= counts[static_cast<std::size_t>(len)];
            if (left < 0) {
                return result<huffman_code>::err(invalid_error("VP8L Huffman code is oversubscribed"));
            }
        }
        std::array<int, 16> offsets{};
        int next_code = 0;
        int running = 0;
        for (int len = 1; len <= 15; ++len) {
            code.first_code_[static_cast<std::size_t>(len)] = next_code;
            code.counts_[static_cast<std::size_t>(len)] = counts[static_cast<std::size_t>(len)];
            offsets[static_cast<std::size_t>(len)] = running;
            running += counts[static_cast<std::size_t>(len)];
            next_code = (next_code + counts[static_cast<std::size_t>(len)]) << 1;
        }
        code.symbols_.assign(lengths.size(), 0);
        std::array<int, 16> cursor = offsets;
        for (std::size_t i = 0; i < lengths.size(); ++i) {
            const int len = lengths[i];
            if (len > 0) {
                code.symbols_[static_cast<std::size_t>(cursor[static_cast<std::size_t>(len)]++)] =
                    static_cast<std::uint16_t>(i);
            }
        }
        // Symbols are stored grouped by length; remember each group's base.
        for (int len = 1; len <= 15; ++len) {
            code.base_[static_cast<std::size_t>(len)] = offsets[static_cast<std::size_t>(len)];
        }
        return result<huffman_code>::ok(code);
    }

    result<int> decode(bit_reader& reader) const {
        if (single_symbol_ >= 0) {
            return result<int>::ok(single_symbol_);
        }
        int value = 0;
        for (int len = 1; len <= 15; ++len) {
            auto bit = reader.read(1);
            if (!bit.has_value()) {
                return result<int>::err(bit.error());
            }
            value = (value << 1) | static_cast<int>(bit.value());
            const int index = value - first_code_[static_cast<std::size_t>(len)];
            if (index >= 0 && index < counts_[static_cast<std::size_t>(len)]) {
                return result<int>::ok(static_cast<int>(
                    symbols_[static_cast<std::size_t>(base_[static_cast<std::size_t>(len)]) +
                             static_cast<std::size_t>(index)]));
            }
        }
        return result<int>::err(invalid_error("VP8L Huffman code is invalid"));
    }

private:
    std::array<int, 16> first_code_{};
    std::array<int, 16> counts_{};
    std::array<int, 16> base_{};
    std::vector<std::uint16_t> symbols_;
    int single_symbol_ = -1;
};

result<huffman_code> read_huffman_code(bit_reader& reader, int alphabet_size) {
    auto simple = reader.read(1);
    if (!simple.has_value()) {
        return result<huffman_code>::err(simple.error());
    }
    std::vector<std::uint8_t> lengths(static_cast<std::size_t>(alphabet_size), 0);
    if (simple.value() != 0) {
        auto num_symbols_minus_one = reader.read(1);
        if (!num_symbols_minus_one.has_value()) {
            return result<huffman_code>::err(num_symbols_minus_one.error());
        }
        auto symbol0_is_8bit = reader.read(1);
        if (!symbol0_is_8bit.has_value()) {
            return result<huffman_code>::err(symbol0_is_8bit.error());
        }
        auto symbol0 = reader.read(symbol0_is_8bit.value() != 0 ? 8 : 1);
        if (!symbol0.has_value()) {
            return result<huffman_code>::err(symbol0.error());
        }
        if (symbol0.value() >= static_cast<std::uint32_t>(alphabet_size)) {
            return result<huffman_code>::err(invalid_error("VP8L simple Huffman symbol out of range"));
        }
        lengths[symbol0.value()] = 1;
        if (num_symbols_minus_one.value() != 0) {
            auto symbol1 = reader.read(8);
            if (!symbol1.has_value()) {
                return result<huffman_code>::err(symbol1.error());
            }
            if (symbol1.value() >= static_cast<std::uint32_t>(alphabet_size) || symbol1.value() == symbol0.value()) {
                return result<huffman_code>::err(invalid_error("VP8L simple Huffman symbol out of range"));
            }
            lengths[symbol1.value()] = 1;
        }
        return huffman_code::from_lengths(lengths);
    }
    auto num_code_lengths = reader.read(4);
    if (!num_code_lengths.has_value()) {
        return result<huffman_code>::err(num_code_lengths.error());
    }
    constexpr std::array<int, 19> kCodeLengthOrder = {17, 18, 0, 1, 2, 3, 4, 5, 16,
                                                      6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    std::array<std::uint8_t, 19> code_length_lengths{};
    const int count = static_cast<int>(num_code_lengths.value()) + 4;
    for (int i = 0; i < count; ++i) {
        auto len = reader.read(3);
        if (!len.has_value()) {
            return result<huffman_code>::err(len.error());
        }
        code_length_lengths[static_cast<std::size_t>(kCodeLengthOrder[static_cast<std::size_t>(i)])] =
            static_cast<std::uint8_t>(len.value());
    }
    auto code_length_code = huffman_code::from_lengths(code_length_lengths);
    if (!code_length_code.has_value()) {
        return result<huffman_code>::err(code_length_code.error());
    }
    // RFC 9649 3.7.2.1.2: a zero bit means every alphabet symbol may be
    // used; a one bit introduces an explicit max_symbol bound.
    int max_symbol = alphabet_size;
    auto use_max_symbol = reader.read(1);
    if (!use_max_symbol.has_value()) {
        return result<huffman_code>::err(use_max_symbol.error());
    }
    if (use_max_symbol.value() != 0) {
        auto length_nbits_bits = reader.read(3);
        if (!length_nbits_bits.has_value()) {
            return result<huffman_code>::err(length_nbits_bits.error());
        }
        const int length_nbits = 2 + 2 * static_cast<int>(length_nbits_bits.value());
        auto max_symbol_bits = reader.read(length_nbits);
        if (!max_symbol_bits.has_value()) {
            return result<huffman_code>::err(max_symbol_bits.error());
        }
        max_symbol = 2 + static_cast<int>(max_symbol_bits.value());
        if (max_symbol > alphabet_size) {
            return result<huffman_code>::err(invalid_error("VP8L max_symbol exceeds alphabet"));
        }
    }
    int index = 0;
    std::uint8_t previous = 8;
    int remaining = max_symbol;
    while (index < alphabet_size) {
      if (remaining == 0) {
        break;
      }
      --remaining;
        auto symbol = code_length_code.value().decode(reader);
        if (!symbol.has_value()) {
            return result<huffman_code>::err(symbol.error());
        }
        if (symbol.value() < 16) {
            lengths[static_cast<std::size_t>(index++)] = static_cast<std::uint8_t>(symbol.value());
            if (symbol.value() != 0) {
                previous = static_cast<std::uint8_t>(symbol.value());
            }
        } else if (symbol.value() == 16) {
            auto extra = reader.read(2);
            if (!extra.has_value()) {
                return result<huffman_code>::err(extra.error());
            }
            const int repeat = 3 + static_cast<int>(extra.value());
            if (index + repeat > alphabet_size) {
                return result<huffman_code>::err(invalid_error("VP8L Huffman repeat overruns alphabet"));
            }
            for (int i = 0; i < repeat; ++i) {
                lengths[static_cast<std::size_t>(index++)] = previous;
            }
        } else if (symbol.value() == 17) {
            auto extra = reader.read(3);
            if (!extra.has_value()) {
                return result<huffman_code>::err(extra.error());
            }
            const int repeat = 3 + static_cast<int>(extra.value());
            if (index + repeat > alphabet_size) {
                return result<huffman_code>::err(invalid_error("VP8L Huffman repeat overruns alphabet"));
            }
            index += repeat;
        } else {
            auto extra = reader.read(7);
            if (!extra.has_value()) {
                return result<huffman_code>::err(extra.error());
            }
            const int repeat = 11 + static_cast<int>(extra.value());
            if (index + repeat > alphabet_size) {
                return result<huffman_code>::err(invalid_error("VP8L Huffman repeat overruns alphabet"));
            }
            index += repeat;
        }
    }
    return huffman_code::from_lengths(lengths);
}

struct huffman_group {
    huffman_code green;
    huffman_code red;
    huffman_code blue;
    huffman_code alpha;
    huffman_code distance;
};

struct entropy_header {
    int cache_bits = 0;
    int meta_bits = 0;
    std::vector<std::uint32_t> meta_image;
    std::uint32_t meta_width = 0;
    std::vector<huffman_group> groups;
};

std::uint32_t subsample_size(std::uint32_t size, int bits) {
    return (size + (1u << bits) - 1u) >> bits;
}

result<std::vector<std::uint32_t>> decode_entropy_image(bit_reader& reader, std::uint32_t width,
                                                        std::uint32_t height, bool allow_meta);

result<entropy_header> read_entropy_header(bit_reader& reader, std::uint32_t width,
                                           std::uint32_t height, bool allow_meta) {
    entropy_header header;
    auto cache_present = reader.read(1);
    if (!cache_present.has_value()) {
        return result<entropy_header>::err(cache_present.error());
    }
    if (cache_present.value() != 0) {
        auto cache_bits = reader.read(4);
        if (!cache_bits.has_value()) {
            return result<entropy_header>::err(cache_bits.error());
        }
        if (cache_bits.value() == 0 || cache_bits.value() > 16) {
            return result<entropy_header>::err(invalid_error("VP8L color cache size out of range"));
        }
        header.cache_bits = static_cast<int>(cache_bits.value());
    }
    std::uint32_t num_groups = 1;
    if (allow_meta) {
        auto meta_present = reader.read(1);
        if (!meta_present.has_value()) {
            return result<entropy_header>::err(meta_present.error());
        }
        if (meta_present.value() != 0) {
            auto meta_bits = reader.read(3);
            if (!meta_bits.has_value()) {
                return result<entropy_header>::err(meta_bits.error());
            }
            header.meta_bits = static_cast<int>(meta_bits.value()) + 2;
            header.meta_width = subsample_size(width, header.meta_bits);
            const std::uint32_t meta_height = subsample_size(height, header.meta_bits);
            auto meta = decode_entropy_image(reader, header.meta_width, meta_height, false);
            if (!meta.has_value()) {
                return result<entropy_header>::err(meta.error());
            }
            header.meta_image = std::move(meta).value();
            std::uint32_t max_index = 0;
            for (const std::uint32_t pixel : header.meta_image) {
                max_index = std::max(max_index, (pixel >> 8) & 0xffffu);
            }
            num_groups = max_index + 1;
            if (num_groups > 1024) {
                return result<entropy_header>::err(invalid_error("VP8L meta prefix group count too large"));
            }
        }
    }
    const int cache_size = header.cache_bits == 0 ? 0 : (1 << header.cache_bits);
    header.groups.reserve(num_groups);
    for (std::uint32_t group_index = 0; group_index < num_groups; ++group_index) {
        huffman_group group;
        auto green = read_huffman_code(reader, 256 + 24 + cache_size);
        if (!green.has_value()) {
            return result<entropy_header>::err(green.error());
        }
        group.green = std::move(green).value();
        auto red = read_huffman_code(reader, 256);
        if (!red.has_value()) {
            return result<entropy_header>::err(red.error());
        }
        group.red = std::move(red).value();
        auto blue = read_huffman_code(reader, 256);
        if (!blue.has_value()) {
            return result<entropy_header>::err(blue.error());
        }
        group.blue = std::move(blue).value();
        auto alpha = read_huffman_code(reader, 256);
        if (!alpha.has_value()) {
            return result<entropy_header>::err(alpha.error());
        }
        group.alpha = std::move(alpha).value();
        auto distance = read_huffman_code(reader, 40);
        if (!distance.has_value()) {
            return result<entropy_header>::err(distance.error());
        }
        group.distance = std::move(distance).value();
        header.groups.push_back(std::move(group));
    }
    return result<entropy_header>::ok(std::move(header));
}

result<int> prefix_value(bit_reader& reader, int code) {
    if (code < 4) {
        return result<int>::ok(code + 1);
    }
    const int extra_bits = (code - 2) >> 1;
    const int offset = (2 + (code & 1)) << extra_bits;
    auto extra = reader.read(extra_bits);
    if (!extra.has_value()) {
        return result<int>::err(extra.error());
    }
    return result<int>::ok(offset + static_cast<int>(extra.value()) + 1);
}

// Plane-code distance map (RFC 9649 Figure 20): (x, y) offsets for
// distance codes 1..120.
constexpr std::array<std::pair<int, int>, 120> kDistanceMap = {{
        {0, 1}, {1, 0}, {1, 1}, {-1, 1}, {0, 2}, {2, 0},
        {1, 2}, {-1, 2}, {2, 1}, {-2, 1}, {2, 2}, {-2, 2},
        {0, 3}, {3, 0}, {1, 3}, {-1, 3}, {3, 1}, {-3, 1},
        {2, 3}, {-2, 3}, {3, 2}, {-3, 2}, {0, 4}, {4, 0},
        {1, 4}, {-1, 4}, {4, 1}, {-4, 1}, {3, 3}, {-3, 3},
        {2, 4}, {-2, 4}, {4, 2}, {-4, 2}, {0, 5}, {3, 4},
        {-3, 4}, {4, 3}, {-4, 3}, {5, 0}, {1, 5}, {-1, 5},
        {5, 1}, {-5, 1}, {2, 5}, {-2, 5}, {5, 2}, {-5, 2},
        {4, 4}, {-4, 4}, {3, 5}, {-3, 5}, {5, 3}, {-5, 3},
        {0, 6}, {6, 0}, {1, 6}, {-1, 6}, {6, 1}, {-6, 1},
        {2, 6}, {-2, 6}, {6, 2}, {-6, 2}, {4, 5}, {-4, 5},
        {5, 4}, {-5, 4}, {3, 6}, {-3, 6}, {6, 3}, {-6, 3},
        {0, 7}, {7, 0}, {1, 7}, {-1, 7}, {5, 5}, {-5, 5},
        {7, 1}, {-7, 1}, {4, 6}, {-4, 6}, {6, 4}, {-6, 4},
        {2, 7}, {-2, 7}, {7, 2}, {-7, 2}, {3, 7}, {-3, 7},
        {7, 3}, {-7, 3}, {5, 6}, {-5, 6}, {6, 5}, {-6, 5},
        {8, 0}, {4, 7}, {-4, 7}, {7, 4}, {-7, 4}, {8, 1},
        {8, 2}, {6, 6}, {-6, 6}, {8, 3}, {5, 7}, {-5, 7},
        {7, 5}, {-7, 5}, {8, 4}, {6, 7}, {-6, 7}, {7, 6},
        {-7, 6}, {8, 5}, {7, 7}, {-7, 7}, {8, 6}, {8, 7},
    }};

result<std::vector<std::uint32_t>> decode_entropy_image(bit_reader& reader, std::uint32_t width,
                                                        std::uint32_t height, bool allow_meta) {
    auto header = read_entropy_header(reader, width, height, allow_meta);
    if (!header.has_value()) {
        return result<std::vector<std::uint32_t>>::err(header.error());
    }
    const std::size_t total = static_cast<std::size_t>(width) * height;
    std::vector<std::uint32_t> pixels(total, 0);
    const int cache_size = header.value().cache_bits == 0 ? 0 : (1 << header.value().cache_bits);
    std::vector<std::uint32_t> cache(static_cast<std::size_t>(cache_size), 0);
    const auto insert_cache = [&](std::uint32_t pixel) {
        if (cache_size > 0) {
            const std::uint32_t hash = (pixel * 0x1e35a7bdu) >> (32 - header.value().cache_bits);
            cache[hash] = pixel;
        }
    };
    std::size_t pos = 0;
    while (pos < total) {
        const std::uint32_t x = static_cast<std::uint32_t>(pos % width);
        const std::uint32_t y = static_cast<std::uint32_t>(pos / width);
        std::uint32_t group_index = 0;
        if (header.value().meta_bits != 0) {
            const std::uint32_t meta_pixel =
                header.value().meta_image[static_cast<std::size_t>(y >> header.value().meta_bits) *
                                       header.value().meta_width +
                                   (x >> header.value().meta_bits)];
            group_index = (meta_pixel >> 8) & 0xffffu;
        }
        if (group_index >= header.value().groups.size()) {
            return result<std::vector<std::uint32_t>>::err(invalid_error("VP8L meta prefix index out of range"));
        }
        const huffman_group& group = header.value().groups[group_index];
        auto green = group.green.decode(reader);
        if (!green.has_value()) {
            return result<std::vector<std::uint32_t>>::err(green.error());
        }
        if (green.value() < 256) {
            auto red = group.red.decode(reader);
            if (!red.has_value()) {
                return result<std::vector<std::uint32_t>>::err(red.error());
            }
            auto blue = group.blue.decode(reader);
            if (!blue.has_value()) {
                return result<std::vector<std::uint32_t>>::err(blue.error());
            }
            auto alpha = group.alpha.decode(reader);
            if (!alpha.has_value()) {
                return result<std::vector<std::uint32_t>>::err(alpha.error());
            }
            const std::uint32_t pixel = (static_cast<std::uint32_t>(alpha.value()) << 24) |
                                        (static_cast<std::uint32_t>(red.value()) << 16) |
                                        (static_cast<std::uint32_t>(green.value()) << 8) |
                                        static_cast<std::uint32_t>(blue.value());
            pixels[pos++] = pixel;
            insert_cache(pixel);
        } else if (green.value() < 256 + 24) {
            auto length = prefix_value(reader, green.value() - 256);
            if (!length.has_value()) {
                return result<std::vector<std::uint32_t>>::err(length.error());
            }
            auto distance_symbol = group.distance.decode(reader);
            if (!distance_symbol.has_value()) {
                return result<std::vector<std::uint32_t>>::err(distance_symbol.error());
            }
            auto distance_code = prefix_value(reader, distance_symbol.value());
            if (!distance_code.has_value()) {
                return result<std::vector<std::uint32_t>>::err(distance_code.error());
            }
            std::int64_t distance = 0;
            if (distance_code.value() <= 120) {
                const auto [dx, dy] = kDistanceMap[static_cast<std::size_t>(distance_code.value() - 1)];
                distance = static_cast<std::int64_t>(dx) +
                           static_cast<std::int64_t>(dy) * static_cast<std::int64_t>(width);
                if (distance < 1) {
                    distance = 1;
                }
            } else {
                distance = static_cast<std::int64_t>(distance_code.value()) - 120;
            }
            if (distance < 1 || distance > static_cast<std::int64_t>(pos) ||
                pos + static_cast<std::size_t>(length.value()) > total) {
                return result<std::vector<std::uint32_t>>::err(invalid_error("VP8L backward reference out of range"));
            }
            for (int i = 0; i < length.value(); ++i) {
                const std::uint32_t pixel =
                    pixels[pos - static_cast<std::size_t>(distance)];
                pixels[pos++] = pixel;
                insert_cache(pixel);
            }
        } else {
            const int cache_index = green.value() - (256 + 24);
            if (cache_index < 0 || cache_index >= cache_size) {
                return result<std::vector<std::uint32_t>>::err(invalid_error("VP8L color cache index out of range"));
            }
            const std::uint32_t pixel = cache[static_cast<std::size_t>(cache_index)];
            pixels[pos++] = pixel;
            insert_cache(pixel);
        }
    }
    return result<std::vector<std::uint32_t>>::ok(std::move(pixels));
}

struct transform {
    int type = 0;
    int size_bits = 0;
    std::vector<std::uint32_t> data;
    std::uint32_t data_width = 0;
    int num_colors = 0;
};

std::uint32_t add_pixels(std::uint32_t a, std::uint32_t b) {
    const std::uint32_t low = (a & 0x00ff00ffu) + (b & 0x00ff00ffu);
    const std::uint32_t high = (a & 0xff00ff00u) + (b & 0xff00ff00u);
    return (low & 0x00ff00ffu) | (high & 0xff00ff00u);
}

std::uint32_t avg2_pixels(std::uint32_t a, std::uint32_t b) {
    return (((a & 0xfefefefeu) >> 1) + ((b & 0xfefefefeu) >> 1) +
            (a & b & 0x01010101u)) &
           0xffffffffu;
}

int clamp_channel(int value) {
    return std::clamp(value, 0, 255);
}

int trunc_half(int value) {
    return value / 2;
}

// The four already-decoded neighbours a VP8L predictor can use.
struct pixel_neighbors {
    std::uint32_t left = 0;
    std::uint32_t top = 0;
    std::uint32_t top_left = 0;
    std::uint32_t top_right = 0;
};

std::uint32_t predict_pixel(int mode, pixel_neighbors n) {
    const std::uint32_t left = n.left;
    const std::uint32_t top = n.top;
    const std::uint32_t top_left = n.top_left;
    const std::uint32_t top_right = n.top_right;
    switch (mode) {
        case 0:
            return 0xff000000u;
        case 1:
            return left;
        case 2:
            return top;
        case 3:
            return top_right;
        case 4:
            return top_left;
        case 5:
            return avg2_pixels(avg2_pixels(left, top_right), top);
        case 6:
            return avg2_pixels(left, top_left);
        case 7:
            return avg2_pixels(left, top);
        case 8:
            return avg2_pixels(top_left, top);
        case 9:
            return avg2_pixels(top, top_right);
        case 10:
            return avg2_pixels(avg2_pixels(left, top_left), avg2_pixels(top, top_right));
        case 11: {
            int dist_left = 0;
            int dist_top = 0;
            for (int shift = 0; shift < 32; shift += 8) {
                const int l = static_cast<int>((left >> shift) & 0xffu);
                const int t = static_cast<int>((top >> shift) & 0xffu);
                const int tl = static_cast<int>((top_left >> shift) & 0xffu);
                const int p = l + t - tl;
                dist_left += std::abs(p - l);
                dist_top += std::abs(p - t);
            }
            return dist_top <= dist_left ? top : left;
        }
        case 12: {
            std::uint32_t out = 0;
            for (int shift = 0; shift < 32; shift += 8) {
                const int l = static_cast<int>((left >> shift) & 0xffu);
                const int t = static_cast<int>((top >> shift) & 0xffu);
                const int tl = static_cast<int>((top_left >> shift) & 0xffu);
                out |= static_cast<std::uint32_t>(clamp_channel(l + t - tl)) << shift;
            }
            return out;
        }
        default: {
            std::uint32_t out = 0;
            for (int shift = 0; shift < 32; shift += 8) {
                const int l = static_cast<int>((left >> shift) & 0xffu);
                const int t = static_cast<int>((top >> shift) & 0xffu);
                const int tl = static_cast<int>((top_left >> shift) & 0xffu);
                const int avg = (l + t) >> 1;
                out |= static_cast<std::uint32_t>(clamp_channel(avg + trunc_half(avg - tl)))
                       << shift;
            }
            return out;
        }
    }
}

// Width and height of the image being transformed.
struct image_extent {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

void apply_predictor(std::vector<std::uint32_t>& pixels, image_extent extent,
                     const transform& item) {
    const std::uint32_t width = extent.width;
    const std::uint32_t height = extent.height;
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * width + x;
            std::uint32_t predicted = 0;
            if (y == 0) {
                predicted = x == 0 ? 0xff000000u : pixels[index - 1];
            } else if (x == 0) {
                predicted = pixels[index - width];
            } else {
                const std::uint32_t mode_pixel =
                    item.data[static_cast<std::size_t>(y >> item.size_bits) * item.data_width +
                              (x >> item.size_bits)];
                const int mode = static_cast<int>((mode_pixel >> 8) & 0x0fu);
                const std::uint32_t left = pixels[index - 1];
                const std::uint32_t top = pixels[index - width];
                const std::uint32_t top_left = pixels[index - width - 1];
                const std::uint32_t top_right =
                    x + 1 < width ? pixels[index - width + 1] : pixels[index - x];
                predicted = predict_pixel(mode, {left, top, top_left, top_right});
            }
            pixels[index] = add_pixels(pixels[index], predicted);
        }
    }
}

// One signed cross-colour coefficient and the channel it is applied to.
struct delta_pair {
    int multiplier = 0;
    int channel = 0;
};

int color_transform_delta(delta_pair pair) {
    const int multiplier = pair.multiplier;
    const int channel = pair.channel;
    const int signed_channel = channel >= 128 ? channel - 256 : channel;
    return (multiplier * signed_channel) >> 5;
}

void apply_cross_color(std::vector<std::uint32_t>& pixels, image_extent extent,
                       const transform& item) {
    const std::uint32_t width = extent.width;
    const std::uint32_t height = extent.height;
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * width + x;
            const std::uint32_t element =
                item.data[static_cast<std::size_t>(y >> item.size_bits) * item.data_width +
                          (x >> item.size_bits)];
            // The three coefficients are signed bytes. Convert them with
            // explicit arithmetic instead of a signed char cast, which is
            // implementation-defined for values above 127.
            const auto as_signed_byte = [](std::uint32_t byte) {
                return byte < 128U ? static_cast<int>(byte) : static_cast<int>(byte) - 256;
            };
            const int green_to_red = as_signed_byte(element & 0xffu);
            const int green_to_blue = as_signed_byte((element >> 8) & 0xffu);
            const int red_to_blue = as_signed_byte((element >> 16) & 0xffu);
            const std::uint32_t pixel = pixels[index];
            const int green = static_cast<int>((pixel >> 8) & 0xffu);
            const int red = static_cast<int>((pixel >> 16) & 0xffu) +
                            color_transform_delta({green_to_red, green});
            const int blue = static_cast<int>(pixel & 0xffu) +
                             color_transform_delta({green_to_blue, green}) +
                             color_transform_delta({red_to_blue, red & 0xff});
            pixels[index] = (pixel & 0xff00ff00u) |
                            (static_cast<std::uint32_t>(red & 0xff) << 16) |
                            static_cast<std::uint32_t>(blue & 0xff);
        }
    }
}

void apply_subtract_green(std::vector<std::uint32_t>& pixels) {
    for (std::uint32_t& pixel : pixels) {
        const std::uint32_t green = (pixel >> 8) & 0xffu;
        const std::uint32_t red = ((pixel >> 16) + green) & 0xffu;
        const std::uint32_t blue = (pixel + green) & 0xffu;
        pixel = (pixel & 0xff00ff00u) | (red << 16) | blue;
    }
}

result<std::vector<std::uint32_t>> apply_color_index(std::vector<std::uint32_t> pixels,
                                                     std::uint32_t width,
                                                     std::uint32_t height,
                                                     const transform& item) {
    // The reference decoder expands the colour map to a fixed 256 entries
    // and zero-fills the entries past num_colors, so an index at or above
    // num_colors selects transparent black instead of failing the image.
    // num_colors is read from eight bits, so it never exceeds 256.
    std::vector<std::uint32_t> palette(256U, 0U);
    for (int i = 0; i < item.num_colors; ++i) {
        const std::uint32_t value = item.data[static_cast<std::size_t>(i)];
        palette[static_cast<std::size_t>(i)] =
            i == 0 ? value : add_pixels(palette[static_cast<std::size_t>(i - 1)], value);
    }
    std::vector<std::uint32_t> out(static_cast<std::size_t>(width) * height, 0);
    if (item.num_colors > 16) {
        for (std::size_t i = 0; i < out.size(); ++i) {
            const std::uint32_t index = (pixels[i] >> 8) & 0xffu;
            out[i] = palette[index];
        }
        return result<std::vector<std::uint32_t>>::ok(out);
    }
    const int bits_per_index = item.num_colors <= 2 ? 1 : (item.num_colors <= 4 ? 2 : 4);
    const int per_byte = 8 / bits_per_index;
    const std::uint32_t packed_width = (width + static_cast<std::uint32_t>(per_byte) - 1) /
                                       static_cast<std::uint32_t>(per_byte);
    const std::uint32_t mask = (1u << bits_per_index) - 1u;
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t packed =
                (pixels[static_cast<std::size_t>(y) * packed_width + x / per_byte] >> 8) & 0xffu;
            const int slot = static_cast<int>(x % static_cast<std::uint32_t>(per_byte));
            const int shift = bits_per_index * slot;
            const std::uint32_t index = (packed >> shift) & mask;
            out[static_cast<std::size_t>(y) * width + x] = palette[index];
        }
    }
    return result<std::vector<std::uint32_t>>::ok(out);
}

// Decodes one VP8L image stream (transforms, entropy image, inverse
// transforms) from a reader positioned at the first transform bit, and
// returns the packed ARGB pixels. Shared by decode_vp8l, which reads the
// 5-byte signature and dimension header first, and decode_vp8l_alpha,
// where ALPH carries no such header and the frame dimensions are known
// from the enclosing VP8 frame.
result<std::vector<std::uint32_t>> decode_vp8l_pixels(bit_reader& reader, std::uint32_t width,
                                                              std::uint32_t height) {
    std::vector<transform> transforms;
    std::array<bool, 4> seen{};
    std::uint32_t current_width = width;
    while (true) {
        auto present = reader.read(1);
        if (!present.has_value()) {
            return result<std::vector<std::uint32_t>>::err(present.error());
        }
        if (present.value() == 0) {
            break;
        }
        auto type = reader.read(2);
        if (!type.has_value()) {
            return result<std::vector<std::uint32_t>>::err(type.error());
        }
        if (seen[type.value()]) {
            return result<std::vector<std::uint32_t>>::err(invalid_error("VP8L transform type repeats"));
        }
        seen[type.value()] = true;
        transform item;
        item.type = static_cast<int>(type.value());
        if (item.type == 0 || item.type == 1) {
            auto size_bits = reader.read(3);
            if (!size_bits.has_value()) {
                return result<std::vector<std::uint32_t>>::err(size_bits.error());
            }
            item.size_bits = static_cast<int>(size_bits.value()) + 2;
            item.data_width = subsample_size(current_width, item.size_bits);
            const std::uint32_t data_height = subsample_size(height, item.size_bits);
            auto data = decode_entropy_image(reader, item.data_width, data_height, false);
            if (!data.has_value()) {
                return result<std::vector<std::uint32_t>>::err(data.error());
            }
            item.data = std::move(data).value();
        } else if (item.type == 3) {
            auto num_colors_minus_one = reader.read(8);
            if (!num_colors_minus_one.has_value()) {
                return result<std::vector<std::uint32_t>>::err(num_colors_minus_one.error());
            }
            item.num_colors = static_cast<int>(num_colors_minus_one.value()) + 1;
            auto data = decode_entropy_image(reader, static_cast<std::uint32_t>(item.num_colors),
                                             1, false);
            if (!data.has_value()) {
                return result<std::vector<std::uint32_t>>::err(data.error());
            }
            item.data = std::move(data).value();
            item.data_width = static_cast<std::uint32_t>(item.num_colors);
            if (item.num_colors <= 16) {
                const int bits_per_index = item.num_colors <= 2 ? 1 : (item.num_colors <= 4 ? 2 : 4);
                const int per_byte = 8 / bits_per_index;
                current_width = (width + static_cast<std::uint32_t>(per_byte) - 1) /
                                static_cast<std::uint32_t>(per_byte);
            }
        }
        transforms.push_back(std::move(item));
    }
    auto decoded_pixels = decode_entropy_image(reader, current_width, height, true);
    if (!decoded_pixels.has_value()) {
        return result<std::vector<std::uint32_t>>::err(decoded_pixels.error());
    }
    auto pixels = std::move(decoded_pixels).take_value();
    for (auto it = transforms.rbegin(); it != transforms.rend(); ++it) {
        if (it->type == 0) {
            apply_predictor(pixels, {current_width, height}, *it);
        } else if (it->type == 1) {
            apply_cross_color(pixels, {current_width, height}, *it);
        } else if (it->type == 2) {
            apply_subtract_green(pixels);
        } else {
            auto expanded = apply_color_index(std::move(pixels), width, height, *it);
            if (!expanded.has_value()) {
                return result<std::vector<std::uint32_t>>::err(expanded.error());
            }
            pixels = std::move(expanded).take_value();
            current_width = width;
        }
    }
    return result<std::vector<std::uint32_t>>::ok(std::move(pixels));
}

}  // namespace

result<std::vector<std::uint8_t>> decode_vp8l(std::span<const std::uint8_t> bitstream,
                                              const webp_limits& limits, webp_size& size,
                                              bool& alpha_used) {
    std::uint32_t& width = size.width;
    std::uint32_t& height = size.height;
    bit_reader reader(bitstream);
    auto signature = reader.read(8);
    if (!signature.has_value()) {
        return result<std::vector<std::uint8_t>>::err(signature.error());
    }
    if (signature.value() != 0x2f) {
        return result<std::vector<std::uint8_t>>::err(invalid_error("VP8L signature byte is not 0x2f"));
    }
    auto width_minus_one = reader.read(14);
    if (!width_minus_one.has_value()) {
        return result<std::vector<std::uint8_t>>::err(width_minus_one.error());
    }
    auto height_minus_one = reader.read(14);
    if (!height_minus_one.has_value()) {
        return result<std::vector<std::uint8_t>>::err(height_minus_one.error());
    }
    auto alpha_flag = reader.read(1);
    if (!alpha_flag.has_value()) {
        return result<std::vector<std::uint8_t>>::err(alpha_flag.error());
    }
    auto version = reader.read(3);
    if (!version.has_value()) {
        return result<std::vector<std::uint8_t>>::err(version.error());
    }
    if (version.value() != 0) {
        return result<std::vector<std::uint8_t>>::err(invalid_error("VP8L version must be zero"));
    }
    width = width_minus_one.value() + 1;
    height = height_minus_one.value() + 1;
    alpha_used = alpha_flag.value() != 0;
    auto gate = checked_decoded_bytes({width, height, 8, limits.max_dimension, limits.max_decoded_bytes});
    if (!gate.has_value()) {
        return result<std::vector<std::uint8_t>>::err(gate.error());
    }
    auto decoded = decode_vp8l_pixels(reader, width, height);
    if (!decoded.has_value()) {
        return result<std::vector<std::uint8_t>>::err(decoded.error());
    }
    std::vector<std::uint32_t> pixels = std::move(decoded).take_value();
    std::vector<std::uint8_t> rgba(pixels.size() * 4, 0);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        const std::uint32_t pixel = pixels[i];
        rgba[i * 4 + 0] = static_cast<std::uint8_t>((pixel >> 16) & 0xffu);
        rgba[i * 4 + 1] = static_cast<std::uint8_t>((pixel >> 8) & 0xffu);
        rgba[i * 4 + 2] = static_cast<std::uint8_t>(pixel & 0xffu);
        rgba[i * 4 + 3] = alpha_used ? static_cast<std::uint8_t>((pixel >> 24) & 0xffu)
                                     : std::uint8_t{255};
    }
    return result<std::vector<std::uint8_t>>::ok(std::move(rgba));
}

result<std::vector<std::uint8_t>> decode_vp8l_alpha(std::span<const std::uint8_t> bitstream,
                                                      const webp_limits& limits,
                                                      std::uint32_t width, std::uint32_t height) {
    auto gate = checked_decoded_bytes({width, height, 8, limits.max_dimension, limits.max_decoded_bytes});
    if (!gate.has_value()) {
        return result<std::vector<std::uint8_t>>::err(gate.error());
    }
    bit_reader reader(bitstream);
    auto decoded = decode_vp8l_pixels(reader, width, height);
    if (!decoded.has_value()) {
        return result<std::vector<std::uint8_t>>::err(decoded.error());
    }
    const std::vector<std::uint32_t> pixels = std::move(decoded).take_value();
    std::vector<std::uint8_t> alpha(pixels.size(), 0);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        alpha[i] = static_cast<std::uint8_t>((pixels[i] >> 8) & 0xffu);
    }
    return result<std::vector<std::uint8_t>>::ok(std::move(alpha));
}

}  // namespace qcore::image::detail
