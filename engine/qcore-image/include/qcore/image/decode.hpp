// SPDX-License-Identifier: Proprietary
// qcore-image: canonical image decode entry (ORDER 55 rules 38-39, PR 2).
//
// decode() and decode_bytes() are the single entry through which callers
// turn an image file into pixels. Format detection sniffs content (magic
// bytes), never the file name: PNG bytes in a file named .tif decode as PNG.
// Unknown magic is kImageUnsupportedFormat.
//
// The result is always the canonical working format
// (rgba16_unorm_premul, see pixel.hpp) in the sRGB working space. The
// conversion pipeline is a layer over the format codecs, not a rewrite of
// them: the #86 codec for the sniffed format parses the file into the
// layered document model, the decode layer flattens that document (PSD:
// the composite image, per rule 38; layered access stays on the #86 PSD
// API), converts the flattened pixels to the canonical format through
// convert(), and colour-transforms from the embedded ICC profile (or
// assumed sRGB for untagged files) to sRGB through colour_transform. The
// transform is skipped when the embedded profile already is sRGB.
//
// Refusals happen before allocation (rule 39): declared dimensions are
// checked with overflow-checked arithmetic against the decode limits
// before a codec allocates, a file larger than the file-size cap is
// refused before it is read, and the injected clock is checked at stage
// boundaries against the decode time budget. Truncated and lying files
// carry their own named codes (errors.hpp 4012-4020).
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/image/colour.hpp"
#include "qcore/image/errors.hpp"
#include "qcore/image/pixel.hpp"

namespace qcore::image {

// The format the bytes were sniffed as. The ORDER 55 gate formats are
// tiff, png, webp and psd/psb; the remaining #86 formats route through the
// same entry so callers have one decode surface. Preserve-only formats the
// document model recognises but does not render (EPS/AI/INDD/RAW) are
// refused with kImageUnsupportedFormat.
enum class source_format : std::uint8_t {
    tiff,
    png,
    webp,
    psd,
    psb,
    jpeg,
    ora,
    pdn,
    kra,
    xcf,
    svg,
    pdf,
};

struct decode_options {
    // Largest canonical pixel buffer a decode may produce, in bytes.
    // Mirrors detail::kImageMaxDecodedBytes in src/limits.hpp (256 MiB);
    // decode.cpp static_asserts the values cannot drift apart.
    std::uint64_t max_decoded_bytes = 268435456;
    // Largest declared width or height, in pixels. Mirrors
    // detail::kImageMaxDimension in src/limits.hpp.
    std::uint32_t max_dimension = 300000;
    // v1 decodes the first frame of a multi-frame container and reports
    // the true frame_count. Setting this false asks for multi-frame
    // decode, which v1 refuses with kImageMultiFrameUnsupported.
    bool first_frame_only = true;
    // Apply the EXIF/TIFF orientation (TIFF tag 274) to the pixels.
    // The raw orientation is reported either way; the pixels change only
    // when this is true. Default false: decode returns stored pixels.
    bool apply_orientation = false;
    // Clock for the decode time budget (detail::kImageDecodeTimeBudgetMs,
    // 2000 ms). Empty means std::chrono::steady_clock::now. Tests inject a
    // fake clock; no test reads the wall clock.
    std::function<std::chrono::steady_clock::time_point()> now;
};

// One decoded image. The pixels live in a profiled_image so the
// assumed-sRGB flag travels with them and cannot be dropped by copying the
// buffer alone. After decode the pixels are in the sRGB working space:
// image().access().profile is the working-space profile, while
// embedded_profile() preserves the source profile bytes exactly as stored
// in the file and assumed_srgb() records whether the source was untagged.
class decoded_image {
public:
    decoded_image(profiled_image image, source_format source,
                  std::vector<std::byte> embedded_profile, std::uint32_t frame_count,
                  bool first_frame_only_applied, std::uint32_t orientation_reported,
                  bool orientation_applied, std::vector<std::byte> exif,
                  std::vector<std::byte> xmp)
        : image_(std::move(image)),
          source_(source),
          embedded_profile_(std::move(embedded_profile)),
          frame_count_(frame_count),
          first_frame_only_applied_(first_frame_only_applied),
          orientation_reported_(orientation_reported),
          orientation_applied_(orientation_applied),
          exif_(std::move(exif)),
          xmp_(std::move(xmp)) {}

    [[nodiscard]] const profiled_image& image() const noexcept { return image_; }
    // Always pixel_format::rgba16_unorm_premul.
    [[nodiscard]] pixel_format format() const noexcept { return image_.access().pixels.format(); }
    [[nodiscard]] std::uint32_t width() const noexcept { return image_.access().pixels.width(); }
    [[nodiscard]] std::uint32_t height() const noexcept { return image_.access().pixels.height(); }
    [[nodiscard]] const pixel_buffer& pixels() const noexcept { return image_.access().pixels; }
    [[nodiscard]] bool assumed_srgb() const noexcept { return image_.profile_assumed_srgb(); }
    [[nodiscard]] source_format source() const noexcept { return source_; }
    // Embedded ICC profile bytes exactly as stored; empty when untagged.
    [[nodiscard]] const std::vector<std::byte>& embedded_profile() const noexcept {
        return embedded_profile_;
    }
    // Frames present in the container (1 for still images). The decoded
    // pixels are always the first frame in v1.
    [[nodiscard]] std::uint32_t frame_count() const noexcept { return frame_count_; }
    // True when the container held more than one frame and only the first
    // was decoded.
    [[nodiscard]] bool first_frame_only_applied() const noexcept {
        return first_frame_only_applied_;
    }
    // Raw EXIF orientation (TIFF tag 274; 1 when the file carries none).
    [[nodiscard]] std::uint32_t orientation_reported() const noexcept {
        return orientation_reported_;
    }
    // True when apply_orientation transformed the pixels.
    [[nodiscard]] bool orientation_applied() const noexcept { return orientation_applied_; }
    // Opaque EXIF and XMP payloads as stored; empty when absent.
    [[nodiscard]] const std::vector<std::byte>& exif() const noexcept { return exif_; }
    [[nodiscard]] const std::vector<std::byte>& xmp() const noexcept { return xmp_; }

private:
    profiled_image image_;
    source_format source_;
    std::vector<std::byte> embedded_profile_;
    std::uint32_t frame_count_;
    bool first_frame_only_applied_;
    std::uint32_t orientation_reported_;
    bool orientation_applied_;
    std::vector<std::byte> exif_;
    std::vector<std::byte> xmp_;
};

// Decode the image at path. The file is stat'ed first: a file larger than
// detail::kImageMaxFileBytes (1 GiB) is refused with kImageFileTooLarge
// before it is read. A missing or unreadable file is kImageDecodeFailed
// with the filesystem reason in the message.
result<decoded_image> decode(const std::filesystem::path& path,
                             const decode_options& options = {});

// Decode image bytes already in memory. This is the entry the corpus
// harness and the WIC parity tests share with decode().
result<decoded_image> decode_bytes(std::span<const std::byte> bytes,
                                   const decode_options& options = {});

}  // namespace qcore::image
