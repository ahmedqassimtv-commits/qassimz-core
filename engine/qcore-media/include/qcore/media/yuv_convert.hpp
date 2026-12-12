// qcore::media::yuv_convert — zero-allocation BT.709 limited-range
// RGBA8 <-> YUV (I420, NV12, UYVY) conversion.
//
// Complexity: O(W * H) time, O(1) auxiliary space (zero heap allocations per
// call; operates strictly on caller-provided source and destination buffers).
#pragma once

#include "qcore/media/frame.hpp"
#include "qcore/result.hpp"

namespace qcore::media {

struct conversion_io {
  const frame_desc* src = nullptr;
  const frame_desc* dst = nullptr;
};

// Converts full-range RGBA8 (src) into BT.709 limited-range YUV (dst: i420,
// nv12, or uyvy). Alpha is ignored. Validates both descriptors, dimensions,
// strides, buffer sizes, and non-overlapping memory before writing.
[[nodiscard]] result<void> convert_rgba8_to_yuv_bt709_limited(
    const conversion_io& io);

// Converts BT.709 limited-range YUV (src: i420, nv12, or uyvy) into full-range
// RGBA8 (dst) with alpha set to 255. Validates both descriptors, dimensions,
// strides, buffer sizes, and non-overlapping memory before writing.
[[nodiscard]] result<void> convert_yuv_bt709_limited_to_rgba8(
    const conversion_io& io);

}  // namespace qcore::media
