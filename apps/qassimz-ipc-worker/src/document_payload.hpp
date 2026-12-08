// apps/qassimz-ipc-worker — portable image.open_document payload encoder
// and handler (ORDER 57).
//
// No Win32 APIs: compiled into qassimz-ipc-worker-prod-objects on both
// Windows and Linux. Encodes document header and flat depth-first layer
// metadata only — never pixel bytes, masks, effects, preserved blocks,
// ICC, or EXIF data.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/result.hpp"

namespace qassimz::worker {

inline constexpr std::string_view kOpenDocumentRequestType =
    "image.open_document";
inline constexpr std::size_t kMaxDocumentBytes = 256ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxReplyBytes = 60ULL * 1024ULL;
inline constexpr std::size_t kMaxPathBytes = 32767;

struct document_error_reply {
  std::string_view code;
  std::string_view message;
};

[[nodiscard]] std::string_view colour_mode_name(qcore::image::color_mode mode);
[[nodiscard]] std::string_view layer_kind_name(qcore::image::layer_kind kind);
[[nodiscard]] std::string_view blend_mode_name(qcore::image::blend_mode blend);
[[nodiscard]] std::string_view image_error_code_name(int error_code);

// Payload validator for image.open_document (strict JSON object with
// exactly one key "path" whose value is a non-empty UTF-8 string of at
// most kMaxPathBytes bytes).
[[nodiscard]] bool validate_open_document_payload(
    const std::vector<std::uint8_t>& payload);

// Encodes a named failure reply {"ok":false,"code":...,"message":...}.
[[nodiscard]] std::vector<std::uint8_t> encode_document_error(
    document_error_reply error);

// Encodes document header and flat depth-first layer metadata. If the
// encoded JSON exceeds kMaxReplyBytes, discards it and returns a
// too_many_layers failure reply instead of truncating.
[[nodiscard]] std::vector<std::uint8_t> encode_document_reply(
    const qcore::image::image_document& doc);

// Production router handler for image.open_document. Always returns ok()
// carrying either the flat success payload or a named failure payload.
[[nodiscard]] qcore::result<std::vector<std::uint8_t>> handle_open_document(
    const std::vector<std::uint8_t>& payload);

}  // namespace qassimz::worker
