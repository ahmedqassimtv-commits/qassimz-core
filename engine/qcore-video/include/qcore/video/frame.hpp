// qcore::video::frame — an owning frame whose layout is exactly what
// qcore::media::frame_desc describes (video Stage A).
//
// There is no second frame type in this module. The frame type the rest of the
// engine speaks is qcore::media::frame_desc, the ABI's own descriptor
// (ORDER 65 section 3.4); a decoder, a plugin and a surface all exchange that
// value. What qcore-media does not carry is ownership: frame_desc is a pointer
// plus numbers, so a caller that wants to keep a frame has to own the bytes
// itself. This class is that owner and nothing else: it allocates storage for
// one descriptor, hands the descriptor out as a view, and refuses a shape it
// cannot lay out.
//
// Nothing here decodes, converts, scales or uploads. A frame is created, filled
// through mutable_bytes(), and read through bytes() or view().
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qcore/media/frame.hpp"
#include "qcore/result.hpp"

namespace qcore::video {

// The largest frame this module will allocate, in bytes. The same number
// qcore-image uses for one decoded buffer (decode_options::max_decoded_bytes),
// because both are "one frame in memory" and two different answers to that
// question in one engine would be a bug waiting for a 16-bit 8K timeline.
inline constexpr std::size_t kMaxFrameBytes = 268435456;

// Width and height travel together so a call site cannot swap them
// (bugprone-easily-swappable-parameters). Same shape as qcore-image's
// image_dimensions, for the same reason.
struct frame_shape {
  std::uint32_t width = 0;
  std::uint32_t height = 0;

  bool operator==(const frame_shape& other) const = default;
};

// One frame's pixels, owned. Move-only: two owners of one buffer would each
// believe they could write to it, and the descriptor handed out by view()
// would then describe memory the other one is changing.
class frame {
 public:
  // Rows packed: stride is width times the format's bytes per pixel.
  static result<frame> create(media::pixel_format format, frame_shape shape);

  // A caller-chosen row stride, for a producer that pads rows. Zero means
  // packed, which is the same as the two-argument form.
  static result<frame> create(media::pixel_format format, frame_shape shape,
                              std::uint32_t stride);

  media::pixel_format format() const noexcept { return format_; }
  frame_shape shape() const noexcept { return shape_; }
  std::uint32_t width() const noexcept { return shape_.width; }
  std::uint32_t height() const noexcept { return shape_.height; }
  std::uint32_t stride() const noexcept { return stride_; }
  std::size_t size_bytes() const noexcept { return storage_.size(); }

  std::span<const std::byte> bytes() const noexcept {
    return std::span<const std::byte>(storage_.data(), storage_.size());
  }
  std::span<std::byte> mutable_bytes() noexcept {
    return std::span<std::byte>(storage_.data(), storage_.size());
  }

  // The descriptor over this frame's storage, for anything that speaks the
  // media frame (a plugin render, a surface upload, a test). Valid by
  // construction: create() runs media::validate over exactly this value
  // before it hands the frame out, and a test asserts it for every format.
  //
  // A frame held by a cache is shared and treated as immutable: writing
  // through mutable_bytes() of a shared frame changes what every holder sees.
  [[nodiscard]] media::frame_desc view() noexcept;

  frame(const frame&) = delete;
  frame& operator=(const frame&) = delete;
  frame(frame&&) noexcept = default;
  frame& operator=(frame&&) noexcept = default;
  ~frame() = default;

 private:
  frame(media::pixel_format format, frame_shape shape, std::uint32_t stride,
        std::vector<std::byte> storage);

  media::pixel_format format_;
  frame_shape shape_;
  std::uint32_t stride_;
  std::vector<std::byte> storage_;
};

}  // namespace qcore::video
