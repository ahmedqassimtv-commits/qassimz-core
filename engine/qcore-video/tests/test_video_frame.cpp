// qcore-video frame tests (video Stage A).
//
// Every expected number is the arithmetic in the comment: rgba8 is 4 bytes per
// pixel and rgba16 is 8, so 3x2 rgba8 is 12 bytes a row and 24 bytes a frame,
// and 3x2 rgba16 is 24 a row and 48 a frame.
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/media/frame.hpp"
#include "qcore/result.hpp"
#include "qcore/video/errors.hpp"
#include "qcore/video/frame.hpp"

namespace {

using qcore::media::pixel_format;
using qcore::video::frame;
using qcore::video::frame_shape;

[[nodiscard]] frame_shape shape_of(std::uint32_t width, std::uint32_t height) {
  return frame_shape{.width = width, .height = height};
}

// The code of a refusal, so a test asserts which refusal it got rather than
// only that something failed.
// The code of a refusal. A call that returned a value instead is reported as a
// failure rather than read through error(), which would abort the whole binary
// and hide the tests after it.
template <typename T>
[[nodiscard]] int refusal_code(const qcore::result<T>& refused) {
  if (refused.has_value()) {
    ADD_FAILURE() << "expected a refusal, and the call returned a value";
    return 0;
  }
  return refused.error().code;
}

}  // namespace

TEST(VideoFrame, PacksRowsForRgba8) {
  // 3 pixels of 4 bytes is a 12-byte row, and 2 rows is 24 bytes.
  const auto created = frame::create(pixel_format::rgba8, shape_of(3, 2));
  ASSERT_TRUE(created.has_value());
  const frame& image = created.value();
  EXPECT_EQ(image.format(), pixel_format::rgba8);
  EXPECT_EQ(image.width(), 3U);
  EXPECT_EQ(image.height(), 2U);
  EXPECT_EQ(image.stride(), 12U);
  EXPECT_EQ(image.size_bytes(), std::size_t{24});
  EXPECT_EQ(image.bytes().size(), std::size_t{24});
}

TEST(VideoFrame, PacksRowsForRgba16) {
  // 3 pixels of 8 bytes is a 24-byte row, and 2 rows is 48 bytes.
  const auto created = frame::create(pixel_format::rgba16, shape_of(3, 2));
  ASSERT_TRUE(created.has_value());
  const frame& image = created.value();
  EXPECT_EQ(image.stride(), 24U);
  EXPECT_EQ(image.size_bytes(), std::size_t{48});
}

TEST(VideoFrame, ViewIsAValidMediaDescriptorForBothFormats) {
  for (const pixel_format format : {pixel_format::rgba8, pixel_format::rgba16}) {
    auto created = frame::create(format, shape_of(3, 2));
    ASSERT_TRUE(created.has_value());
    frame image = std::move(created).take_value();
    const auto desc = image.view();
    EXPECT_EQ(desc.width, 3U);
    EXPECT_EQ(desc.height, 2U);
    EXPECT_EQ(desc.stride, image.stride());
    EXPECT_EQ(desc.format, format);
    EXPECT_EQ(desc.data, reinterpret_cast<std::uint8_t*>(image.mutable_bytes().data()));
    EXPECT_EQ(desc.data_bytes, image.size_bytes());
    // The point of reusing media::frame_desc is that what we hand out is a
    // descriptor qcore-media itself accepts.
    const auto checked = qcore::media::validate(desc);
    EXPECT_TRUE(checked.has_value());
  }
}

TEST(VideoFrame, AConstFrameOffersOnlyTheReadOnlyView) {
  // The const overload is a compile-time rule, so the static assertion is the
  // real test: a holder of a shared frame cannot reach a writable descriptor.
  // The expectations below pin that the read-only view is a view of the same
  // bytes rather than a copy with the same numbers.
  auto created = frame::create(pixel_format::rgba8, shape_of(3, 2));
  ASSERT_TRUE(created.has_value());
  frame image = std::move(created).take_value();
  image.mutable_bytes()[5] = std::byte{0x2a};

  const frame& shared = image;
  static_assert(std::is_same_v<decltype(shared.view()), qcore::video::frame_view>,
                "a const frame hands out the read-only view");
  const auto read_only = shared.view();
  EXPECT_EQ(read_only.width, 3U);
  EXPECT_EQ(read_only.height, 2U);
  EXPECT_EQ(read_only.stride, image.stride());
  EXPECT_EQ(read_only.format, pixel_format::rgba8);
  EXPECT_EQ(read_only.data_bytes, image.size_bytes());
  EXPECT_EQ(read_only.data,
            reinterpret_cast<const std::uint8_t*>(image.bytes().data()));
  EXPECT_EQ(read_only.data[5], static_cast<std::uint8_t>(0x2a));
  // The writable descriptor and the read-only one describe one buffer.
  const auto writable = image.view();
  EXPECT_EQ(static_cast<const void*>(writable.data),
            static_cast<const void*>(read_only.data));
}

TEST(VideoFrame, RefusesAZeroWidth) {
  EXPECT_EQ(refusal_code(frame::create(pixel_format::rgba8, shape_of(0, 2))),
            qcore::video::errors::kVideoFrameShapeRefused);
}

TEST(VideoFrame, RefusesAZeroHeight) {
  EXPECT_EQ(refusal_code(frame::create(pixel_format::rgba8, shape_of(2, 0))),
            qcore::video::errors::kVideoFrameShapeRefused);
}

TEST(VideoFrame, RefusesAnUnknownPixelFormat) {
  const auto unknown = static_cast<pixel_format>(9);
  EXPECT_EQ(refusal_code(frame::create(unknown, shape_of(2, 2))),
            qcore::video::errors::kVideoFrameShapeRefused);
}

TEST(VideoFrame, RefusesAStrideShorterThanARow) {
  // A 4-pixel rgba8 row is 16 bytes, so a stride of 15 would overlap rows.
  EXPECT_EQ(refusal_code(frame::create(pixel_format::rgba8, shape_of(4, 2), 15U)),
            qcore::video::errors::kVideoFrameShapeRefused);
}

TEST(VideoFrame, RefusesAStrideThatIsNotAWholeNumberOfPixels) {
  // A 3-pixel rgba16 row is 24 bytes; 26 is longer than the row and is not a
  // multiple of the 8-byte pixel, so row starts would land mid-pixel.
  EXPECT_EQ(refusal_code(frame::create(pixel_format::rgba16, shape_of(3, 2), 26U)),
            qcore::video::errors::kVideoFrameShapeRefused);
}

TEST(VideoFrame, AcceptsAPaddedStride) {
  // A 16-byte stride for a 12-byte row is padding, which a producer may want:
  // 2 rows is 32 bytes and the descriptor is still valid.
  auto created = frame::create(pixel_format::rgba8, shape_of(3, 2), 16U);
  ASSERT_TRUE(created.has_value());
  frame image = std::move(created).take_value();
  EXPECT_EQ(image.stride(), 16U);
  EXPECT_EQ(image.size_bytes(), std::size_t{32});
  EXPECT_TRUE(qcore::media::validate(image.view()).has_value());
}

TEST(VideoFrame, RefusesAFrameOverTheByteCap) {
  // 65536 pixels of 4 bytes is a 262144-byte row; 4096 rows is 1 GiB, four
  // times the 256 MiB cap.
  EXPECT_EQ(refusal_code(frame::create(pixel_format::rgba8, shape_of(65536, 4096))),
            qcore::video::errors::kVideoFrameTooLarge);
}

TEST(VideoFrame, ZeroesTheStorageOnCreation) {
  auto created = frame::create(pixel_format::rgba8, shape_of(2, 2));
  ASSERT_TRUE(created.has_value());
  const frame& image = created.value();
  for (const std::byte value : image.bytes()) {
    EXPECT_EQ(value, std::byte{0});
  }
}

TEST(VideoFrame, UninitialisedCreationHasTheSameLayoutAndIsWritable) {
  // The path a decoder uses: same layout, same descriptor validity, no zero
  // fill. That the bytes are not zeroed is deliberately not asserted - the
  // allocator may hand back a zeroed page - so what is pinned is the layout,
  // the descriptor, and that every byte is writable, which is all a decoder
  // needs from it.
  auto created = frame::create_uninitialised(pixel_format::rgba8, shape_of(3, 2));
  ASSERT_TRUE(created.has_value());
  frame image = std::move(created).take_value();
  EXPECT_EQ(image.stride(), 12U);
  EXPECT_EQ(image.size_bytes(), std::size_t{24});
  EXPECT_EQ(image.view().data_bytes, image.size_bytes());
  EXPECT_TRUE(qcore::media::validate(image.view()).has_value());
  auto pixels = image.mutable_bytes();
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    pixels[i] = static_cast<std::byte>(i + 1U);
  }
  EXPECT_EQ(image.bytes()[0], std::byte{1});
  EXPECT_EQ(image.bytes()[23], std::byte{24});
  // The same refusals as create(): the uninitialised path is a storage
  // decision, not a way past the shape checks.
  EXPECT_EQ(refusal_code(frame::create_uninitialised(pixel_format::rgba8, shape_of(0, 2))),
            qcore::video::errors::kVideoFrameShapeRefused);
  EXPECT_EQ(refusal_code(frame::create_uninitialised(pixel_format::rgba8, shape_of(2, 2), 4U)),
            qcore::video::errors::kVideoFrameShapeRefused);
}

TEST(VideoFrame, MutableBytesAreWritable) {
  auto created = frame::create(pixel_format::rgba8, shape_of(2, 2));
  ASSERT_TRUE(created.has_value());
  frame image = std::move(created).take_value();
  image.mutable_bytes()[3] = std::byte{0x7f};
  EXPECT_EQ(image.bytes()[3], std::byte{0x7f});
}

TEST(VideoFrame, IsMoveOnly) {
  static_assert(!std::is_copy_constructible_v<frame>);
  static_assert(!std::is_copy_assignable_v<frame>);
  static_assert(std::is_move_constructible_v<frame>);
  SUCCEED();
}

TEST(VideoFrame, CarriesTheModuleCategory) {
  const auto refused = frame::create(pixel_format::rgba8, shape_of(0, 0));
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().category, std::string(qcore::video::errors::kCategory));
  EXPECT_EQ(refused.error().code, qcore::video::errors::kVideoFrameShapeRefused);
}

TEST(VideoFrame, ShapeEqualityComparesBothFields) {
  EXPECT_TRUE(shape_of(2, 3) == shape_of(2, 3));
  EXPECT_FALSE(shape_of(2, 3) == shape_of(3, 2));
}
