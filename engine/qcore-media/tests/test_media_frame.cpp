// qcore-media frame descriptor tests (ORDER 65 item 1, Stage B).
//
// Each test states the descriptor it builds in pixels and bytes, so the
// expected numbers are the arithmetic in the comment: a 4-pixel RGBA8 row is
// 4 * 4 = 16 bytes, a 2-pixel RGBA16 row is 2 * 8 = 16 bytes, and so on.
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>

#include "qcore/error.hpp"
#include "qcore/media/errors.hpp"
#include "qcore/media/frame.hpp"

namespace {

using qcore::media::bytes_per_pixel;
using qcore::media::frame_desc;
using qcore::media::pixel_format;
using qcore::media::validate;

// A buffer large enough for every descriptor below: 4 x 2 RGBA16 is
// 4 pixels * 8 bytes * 2 rows = 64 bytes.
using buffer_type = std::array<std::uint8_t, 64>;

}  // namespace

TEST(MediaFrame, AcceptsTightlyPackedRgba8) {
  // 4 x 2 pixels, 4 bytes per pixel: a row is 16 bytes and the buffer is
  // 16 * 2 = 32 bytes.
  buffer_type buffer{};
  const frame_desc frame{.width = 4,
                         .height = 2,
                         .stride = 16,
                         .format = pixel_format::rgba8,
                         .data = buffer.data(),
                         .data_bytes = 32};
  const auto checked = validate(frame);
  ASSERT_TRUE(checked.has_value());
}

TEST(MediaFrame, AcceptsPaddedStride) {
  // 3 x 2 pixels: a row is 3 * 4 = 12 bytes of pixels, padded to a 16-byte
  // stride, so the buffer is 16 * 2 = 32 bytes with 4 bytes of padding per row.
  buffer_type buffer{};
  const frame_desc frame{.width = 3,
                         .height = 2,
                         .stride = 16,
                         .format = pixel_format::rgba8,
                         .data = buffer.data(),
                         .data_bytes = 32};
  const auto checked = validate(frame);
  ASSERT_TRUE(checked.has_value());
}

TEST(MediaFrame, AcceptsRgba16) {
  // 2 x 2 pixels at 8 bytes per pixel: a row is 16 bytes, the buffer 32.
  buffer_type buffer{};
  const frame_desc frame{.width = 2,
                         .height = 2,
                         .stride = 16,
                         .format = pixel_format::rgba16,
                         .data = buffer.data(),
                         .data_bytes = 32};
  const auto checked = validate(frame);
  ASSERT_TRUE(checked.has_value());
}

TEST(MediaFrame, RejectsShortStride) {
  // 4 pixels of RGBA8 need a 16-byte stride; 12 would make row 1 start inside
  // row 0. Refused, with the two numbers in the message.
  buffer_type buffer{};
  const frame_desc frame{.width = 4,
                         .height = 2,
                         .stride = 12,
                         .format = pixel_format::rgba8,
                         .data = buffer.data(),
                         .data_bytes = 32};
  const auto checked = validate(frame);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::errors::kInvalidArgument);
  EXPECT_STREQ(checked.error().category.c_str(),
               qcore::media::errors::kCategory);
  EXPECT_NE(checked.error().message.find("stride 12"), std::string::npos);
  EXPECT_NE(checked.error().message.find("smaller than width times pixel size"),
            std::string::npos);
}

TEST(MediaFrame, RejectsUnknownFormat) {
  // 7 is not one of the two v1 formats, so the row size is undefined and the
  // descriptor is refused as unsupported rather than guessed at.
  buffer_type buffer{};
  const frame_desc frame{.width = 4,
                         .height = 2,
                         .stride = 16,
                         .format = static_cast<pixel_format>(7),
                         .data = buffer.data(),
                         .data_bytes = 32};
  const auto checked = validate(frame);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::errors::kUnsupported);
  EXPECT_NE(checked.error().message.find("unknown pixel format"),
            std::string::npos);
}

TEST(MediaFrame, RejectsZeroDimensions) {
  // A zero width or height describes no pixels, so there is nothing to
  // validate a stride against.
  buffer_type buffer{};
  const frame_desc no_width{.width = 0,
                            .height = 2,
                            .stride = 16,
                            .format = pixel_format::rgba8,
                            .data = buffer.data(),
                            .data_bytes = 32};
  const auto width_checked = validate(no_width);
  ASSERT_FALSE(width_checked.has_value());
  EXPECT_EQ(width_checked.error().code, qcore::errors::kInvalidArgument);

  const frame_desc no_height{.width = 4,
                             .height = 0,
                             .stride = 16,
                             .format = pixel_format::rgba8,
                             .data = buffer.data(),
                             .data_bytes = 32};
  const auto height_checked = validate(no_height);
  ASSERT_FALSE(height_checked.has_value());
}

TEST(MediaFrame, RejectsShortBuffer) {
  // The shape is right (16-byte stride, 2 rows = 32 bytes) but the buffer is
  // one byte short of it.
  buffer_type buffer{};
  const frame_desc frame{.width = 4,
                         .height = 2,
                         .stride = 16,
                         .format = pixel_format::rgba8,
                         .data = buffer.data(),
                         .data_bytes = 31};
  const auto checked = validate(frame);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(checked.error().message.find("data_bytes 31"), std::string::npos);
}

TEST(MediaFrame, RejectsNullData) {
  // A descriptor with a shape but no buffer is refused: a caller that forgot
  // the allocation must not reach a renderer.
  const frame_desc frame{.width = 4,
                         .height = 2,
                         .stride = 16,
                         .format = pixel_format::rgba8,
                         .data = nullptr,
                         .data_bytes = 32};
  const auto checked = validate(frame);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(checked.error().message.find("null"), std::string::npos);
}

TEST(MediaFrame, RejectsMisalignedStride) {
  // RGBA16 pixels are 8 bytes wide, so a 20-byte stride would put row 1 two
  // bytes into a pixel: 20 % 8 = 4.
  buffer_type buffer{};
  const frame_desc frame{.width = 2,
                         .height = 2,
                         .stride = 20,
                         .format = pixel_format::rgba16,
                         .data = buffer.data(),
                         .data_bytes = 40};
  const auto checked = validate(frame);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(checked.error().message.find("not a whole number"),
            std::string::npos);
}

TEST(MediaFrame, BytesPerPixelMatchesFormats) {
  // The two v1 formats, and a value that is neither.
  EXPECT_EQ(bytes_per_pixel(pixel_format::rgba8), 4U);
  EXPECT_EQ(bytes_per_pixel(pixel_format::rgba16), 8U);
  EXPECT_EQ(bytes_per_pixel(static_cast<pixel_format>(2)), 0U);
}
