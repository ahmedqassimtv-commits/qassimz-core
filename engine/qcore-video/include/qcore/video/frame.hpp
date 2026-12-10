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
#include <memory>
#include <span>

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

// A read-only descriptor over a frame's pixels: the fields of
// qcore::media::frame_desc with a const pointer, so a holder of a shared frame
// can hand the numbers to a consumer that must not write. The writable
// descriptor stays qcore::media::frame_desc, because that is the ABI's own
// value and a producer filling a frame needs that form; this is its const twin
// inside this module, and it is what view() returns from a const frame.
struct frame_view {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t stride = 0;
  media::pixel_format format = media::pixel_format::rgba8;
  const std::uint8_t* data = nullptr;
  std::size_t data_bytes = 0;

  bool operator==(const frame_view& other) const = default;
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

  // The same frame with storage that is not initialised. Only a decoder may
  // use this, and it is the reason the two paths exist: a decoder writes every
  // byte of a frame before anybody sees it, so zeroing the buffer first is a
  // full extra pass over the frame for nothing. Measured on one core of an
  // EPYC 9655 at gcc -O2: the zero pass costs 0.057 ms at 1080p and 0.24 ms at
  // 4K, about half the allocate-and-write path (REG-193). Every other caller
  // uses create(), which zeroes: a frame handed to a consumer with
  // uninitialised bytes is a leak of whatever was in that memory.
  static result<frame> create_uninitialised(media::pixel_format format,
                                            frame_shape shape);

  // As above, with a caller-chosen row stride. Zero means packed.
  static result<frame> create_uninitialised(media::pixel_format format,
                                            frame_shape shape,
                                            std::uint32_t stride);

  media::pixel_format format() const noexcept { return format_; }
  frame_shape shape() const noexcept { return shape_; }
  std::uint32_t width() const noexcept { return shape_.width; }
  std::uint32_t height() const noexcept { return shape_.height; }
  std::uint32_t stride() const noexcept { return stride_; }
  std::size_t size_bytes() const noexcept { return storage_bytes_; }

  std::span<const std::byte> bytes() const noexcept {
    return std::span<const std::byte>(storage_.get(), storage_bytes_);
  }
  std::span<std::byte> mutable_bytes() noexcept {
    return std::span<std::byte>(storage_.get(), storage_bytes_);
  }

  // The descriptor over this frame's storage, for anything that speaks the
  // media frame (a plugin render, a surface upload, a test). Valid by
  // construction: create() runs media::validate over exactly this value
  // before it hands the frame out, and a test asserts it for every format.
  //
  // This writable form belongs to a producer that still owns the frame
  // outright. Once a frame is shared it travels as std::shared_ptr<const
  // frame> (a cache hit, a delivered response), and view() on that yields the
  // read-only frame_view below, so writing to a frame another holder is
  // reading is a compile error rather than a comment.
  [[nodiscard]] media::frame_desc view() noexcept;

  // The read-only descriptor over this frame's storage: the same numbers and a
  // const data pointer. This is the only view a const frame offers.
  [[nodiscard]] frame_view view() const noexcept;

  frame(const frame&) = delete;
  frame& operator=(const frame&) = delete;
  frame(frame&&) noexcept = default;
  frame& operator=(frame&&) noexcept = default;
  ~frame() = default;

 private:
  frame(media::pixel_format format, frame_shape shape, std::uint32_t stride,
        std::unique_ptr<std::byte[]> storage, std::size_t storage_bytes);

  // The layout arithmetic and the refusal checks, shared by both creation
  // paths. It allocates but does not initialise: create() zeroes the result and
  // create_uninitialised() hands it over as it is.
  [[nodiscard]] static result<frame> build(media::pixel_format format,
                                           frame_shape shape,
                                           std::uint32_t stride);

  media::pixel_format format_;
  frame_shape shape_;
  std::uint32_t stride_;
  std::unique_ptr<std::byte[]> storage_;
  std::size_t storage_bytes_ = 0;
};

}  // namespace qcore::video
