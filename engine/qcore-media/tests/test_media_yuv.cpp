// qcore-media YUV pixel formats (I420, NV12, UYVY) and BT.709 limited-range
// YUV <-> RGBA conversion tests (REG-220).
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "qcore/media/errors.hpp"
#include "qcore/media/frame.hpp"
#include "qcore/media/yuv_convert.hpp"

namespace {

using qcore::media::bytes_per_pixel;
using qcore::media::compute_frame_layout;
using qcore::media::conversion_io;
using qcore::media::convert_rgba8_to_yuv_bt709_limited;
using qcore::media::convert_yuv_bt709_limited_to_rgba8;
using qcore::media::frame_desc;
using qcore::media::frame_shape_spec;
using qcore::media::frame_size_bytes;
using qcore::media::pixel_format;
using qcore::media::plane_count;
using qcore::media::plane_name;
using qcore::media::validate;

struct rgb_color {
  std::uint8_t r = 0;
  std::uint8_t g = 0;
  std::uint8_t b = 0;
};

struct block_rect { std::uint32_t x0 = 0; std::uint32_t y0 = 0; std::uint32_t bw = 0; std::uint32_t bh = 0; }; void fill_rgba8_block(const frame_desc& frame, block_rect rect, rgb_color color) {
  for (std::uint32_t y = rect.y0; y < rect.y0 + rect.bh; ++y) {
    std::uint8_t* row = frame.data + (static_cast<std::size_t>(y) * frame.stride);
    for (std::uint32_t x = rect.x0; x < rect.x0 + rect.bw; ++x) {
      const std::size_t off = static_cast<std::size_t>(x) * std::size_t{4};
      row[off] = color.r;
      row[off + 1] = color.g;
      row[off + 2] = color.b;
      row[off + 3] = 200U;
    }
  }
}

struct u8_pair { std::uint8_t actual = 0; std::uint8_t expected = 0; }; int abs_diff_u8(u8_pair p) noexcept { return std::abs(static_cast<int>(p.actual) - static_cast<int>(p.expected)); }

TEST(MediaYuv, PlaneNamesAndCountsMatchAllFormats) {
  EXPECT_EQ(plane_count(pixel_format::rgba8), 1U);
  EXPECT_EQ(plane_name(pixel_format::rgba8, 0U), "RGBA");
  EXPECT_EQ(plane_name(pixel_format::rgba8, 1U), "");

  EXPECT_EQ(plane_count(pixel_format::i420), 3U);
  EXPECT_EQ(plane_name(pixel_format::i420, 0U), "Y");
  EXPECT_EQ(plane_name(pixel_format::i420, 1U), "U");
  EXPECT_EQ(plane_name(pixel_format::i420, 2U), "V");
  EXPECT_EQ(plane_name(pixel_format::i420, 3U), "");
  EXPECT_EQ(bytes_per_pixel(pixel_format::i420), 0U);

  EXPECT_EQ(plane_count(pixel_format::nv12), 2U);
  EXPECT_EQ(plane_name(pixel_format::nv12, 0U), "Y");
  EXPECT_EQ(plane_name(pixel_format::nv12, 1U), "UV");
  EXPECT_EQ(plane_name(pixel_format::nv12, 2U), "");
  EXPECT_EQ(bytes_per_pixel(pixel_format::nv12), 0U);

  EXPECT_EQ(plane_count(pixel_format::uyvy), 1U);
  EXPECT_EQ(plane_name(pixel_format::uyvy, 0U), "UYVY");
  EXPECT_EQ(bytes_per_pixel(pixel_format::uyvy), 2U);
}

TEST(MediaYuv, FrameSizeBytesComputedForAllYuvFormats) {
  // I420 4x4 tightly packed: Y = 16, U = 4, V = 4 -> 24 bytes.
  const auto i420_tight = frame_size_bytes(frame_shape_spec{
      .format = pixel_format::i420, .width = 4, .height = 4, .stride = 4});
  ASSERT_TRUE(i420_tight.has_value());
  EXPECT_EQ(i420_tight.value(), 24U);

  // I420 4x4 padded stride 8: Y = 32, U = 4*2 = 8, V = 4*2 = 8 -> 48 bytes.
  const auto i420_pad = compute_frame_layout(frame_shape_spec{
      .format = pixel_format::i420, .width = 4, .height = 4, .stride = 8});
  ASSERT_TRUE(i420_pad.has_value());
  EXPECT_EQ(i420_pad.value().total_bytes, 48U);
  EXPECT_EQ(i420_pad.value().planes[0].offset_bytes, 0U);
  EXPECT_EQ(i420_pad.value().planes[1].offset_bytes, 32U);
  EXPECT_EQ(i420_pad.value().planes[2].offset_bytes, 40U);

  // NV12 4x4 padded stride 6: Y = 24, UV = 6*2 = 12 -> 36 bytes.
  const auto nv12_pad = compute_frame_layout(frame_shape_spec{
      .format = pixel_format::nv12, .width = 4, .height = 4, .stride = 6});
  ASSERT_TRUE(nv12_pad.has_value());
  EXPECT_EQ(nv12_pad.value().total_bytes, 36U);
  EXPECT_EQ(nv12_pad.value().planes[1].offset_bytes, 24U);

  // UYVY 4x3 padded stride 12: 12 * 3 = 36 bytes.
  const auto uyvy_pad = frame_size_bytes(frame_shape_spec{
      .format = pixel_format::uyvy, .width = 4, .height = 3, .stride = 12});
  ASSERT_TRUE(uyvy_pad.has_value());
  EXPECT_EQ(uyvy_pad.value(), 36U);
}

TEST(MediaYuv, RejectsInvalidAndMisalignedStridesWithNamedErrors) {
  const auto i420_small = frame_size_bytes(frame_shape_spec{
      .format = pixel_format::i420, .width = 8, .height = 4, .stride = 6});
  ASSERT_FALSE(i420_small.has_value());
  EXPECT_EQ(i420_small.error().code, qcore::media::errors::kStrideTooSmall);

  const auto nv12_odd_stride = frame_size_bytes(frame_shape_spec{
      .format = pixel_format::nv12, .width = 4, .height = 4, .stride = 5});
  ASSERT_FALSE(nv12_odd_stride.has_value());
  EXPECT_EQ(nv12_odd_stride.error().code,
            qcore::media::errors::kStrideMisaligned);

  const auto uyvy_misaligned = frame_size_bytes(frame_shape_spec{
      .format = pixel_format::uyvy, .width = 4, .height = 2, .stride = 10});
  ASSERT_FALSE(uyvy_misaligned.has_value());
  EXPECT_EQ(uyvy_misaligned.error().code,
            qcore::media::errors::kStrideMisaligned);

  std::array<std::uint8_t, 20> small_buf{};
  const auto short_buf = validate(frame_desc{
      .width = 4,
      .height = 4,
      .stride = 4,
      .format = pixel_format::i420,
      .data = small_buf.data(),
      .data_bytes = small_buf.size(),
  });
  ASSERT_FALSE(short_buf.has_value());
  EXPECT_EQ(short_buf.error().code, qcore::media::errors::kBufferTooSmall);
}

TEST(MediaYuv, RejectsOddAndEdgeDimensionsWithNamedErrors) {
  // 1x1 and 3x5 are odd in width (and height) -> rejected for I420, NV12, UYVY.
  for (const auto fmt :
       {pixel_format::i420, pixel_format::nv12, pixel_format::uyvy}) {
    const auto r1x1 = frame_size_bytes(
        frame_shape_spec{.format = fmt, .width = 1, .height = 1, .stride = 4});
    ASSERT_FALSE(r1x1.has_value());
    EXPECT_EQ(r1x1.error().code, qcore::media::errors::kOddDimensionsNotAllowed);

    const auto r3x5 = frame_size_bytes(
        frame_shape_spec{.format = fmt, .width = 3, .height = 5, .stride = 8});
    ASSERT_FALSE(r3x5.has_value());
    EXPECT_EQ(r3x5.error().code, qcore::media::errors::kOddDimensionsNotAllowed);

    // 2x2 is valid for all three YUV formats.
    const auto r2x2 = frame_size_bytes(
        frame_shape_spec{.format = fmt, .width = 2, .height = 2, .stride = 4});
    EXPECT_TRUE(r2x2.has_value());
  }

  // 2x3 (even width, odd height): rejected for 4:2:0, accepted for UYVY 4:2:2.
  const auto i420_2x3 = frame_size_bytes(frame_shape_spec{
      .format = pixel_format::i420, .width = 2, .height = 3, .stride = 4});
  ASSERT_FALSE(i420_2x3.has_value());
  EXPECT_EQ(i420_2x3.error().code,
            qcore::media::errors::kOddDimensionsNotAllowed);

  const auto nv12_2x3 = frame_size_bytes(frame_shape_spec{
      .format = pixel_format::nv12, .width = 2, .height = 3, .stride = 4});
  ASSERT_FALSE(nv12_2x3.has_value());
  EXPECT_EQ(nv12_2x3.error().code,
            qcore::media::errors::kOddDimensionsNotAllowed);

  const auto uyvy_2x3 = frame_size_bytes(frame_shape_spec{
      .format = pixel_format::uyvy, .width = 2, .height = 3, .stride = 4});
  ASSERT_TRUE(uyvy_2x3.has_value());
  EXPECT_EQ(uyvy_2x3.value(), 12U);
}

TEST(MediaYuv, Bt709LimitedRangeReferenceColorsBlackWhiteAndPrimaries) {
  std::array<std::uint8_t, 16> rgba_buf{};
  std::array<std::uint8_t, 6> i420_buf{};
  const frame_desc rgba{.width = 2,
                        .height = 2,
                        .stride = 8,
                        .format = pixel_format::rgba8,
                        .data = rgba_buf.data(),
                        .data_bytes = rgba_buf.size()};
  const frame_desc yuv{.width = 2,
                       .height = 2,
                       .stride = 2,
                       .format = pixel_format::i420,
                       .data = i420_buf.data(),
                       .data_bytes = i420_buf.size()};

  // Black (0, 0, 0) -> Y = 16, U = 128, V = 128.
  fill_rgba8_block(rgba, block_rect{.x0 = 0, .y0 = 0, .bw = 2, .bh = 2}, rgb_color{.r = 0, .g = 0, .b = 0});
  ASSERT_TRUE(
      convert_rgba8_to_yuv_bt709_limited(conversion_io{.src = &rgba, .dst = &yuv})
          .has_value());
  EXPECT_EQ(i420_buf[0], 16U);
  EXPECT_EQ(i420_buf[4], 128U);
  EXPECT_EQ(i420_buf[5], 128U);

  // White (255, 255, 255) -> Y = 235, U = 128, V = 128.
  fill_rgba8_block(rgba, block_rect{.x0 = 0, .y0 = 0, .bw = 2, .bh = 2}, rgb_color{.r = 255, .g = 255, .b = 255});
  ASSERT_TRUE(
      convert_rgba8_to_yuv_bt709_limited(conversion_io{.src = &rgba, .dst = &yuv})
          .has_value());
  EXPECT_EQ(i420_buf[0], 235U);
  EXPECT_EQ(i420_buf[4], 128U);
  EXPECT_EQ(i420_buf[5], 128U);

  // BT.709-6 pure red (255, 0, 0): Y ~= 63, U ~= 102, V ~= 240.
  fill_rgba8_block(rgba, block_rect{.x0 = 0, .y0 = 0, .bw = 2, .bh = 2}, rgb_color{.r = 255, .g = 0, .b = 0});
  ASSERT_TRUE(
      convert_rgba8_to_yuv_bt709_limited(conversion_io{.src = &rgba, .dst = &yuv})
          .has_value());
  EXPECT_LE(abs_diff_u8(u8_pair{.actual = i420_buf[0], .expected = 63U}), 1);
  EXPECT_LE(abs_diff_u8(u8_pair{.actual = i420_buf[4], .expected = 102U}), 1);
  EXPECT_LE(abs_diff_u8(u8_pair{.actual = i420_buf[5], .expected = 240U}), 1);
}

TEST(MediaYuv, RoundTripRgbaToI420ToRgbaWithinChannelTolerance) {
  // 4x4 frame made of four 2x2 solid color blocks (no chroma-edge bleed).
  // Bounded per-channel quantization tolerance for 8-bit limited-range BT.709: <= 2.
  constexpr int kMaxChannelDelta = 2;
  std::array<std::uint8_t, 64> src_buf{};
  std::array<std::uint8_t, 24> yuv_buf{};
  std::array<std::uint8_t, 64> dst_buf{};

  const frame_desc src{.width = 4, .height = 4, .stride = 16,
                       .format = pixel_format::rgba8,
                       .data = src_buf.data(), .data_bytes = src_buf.size()};
  const frame_desc yuv{.width = 4, .height = 4, .stride = 4,
                       .format = pixel_format::i420,
                       .data = yuv_buf.data(), .data_bytes = yuv_buf.size()};
  const frame_desc dst{.width = 4, .height = 4, .stride = 16,
                       .format = pixel_format::rgba8,
                       .data = dst_buf.data(), .data_bytes = dst_buf.size()};

  fill_rgba8_block(src, block_rect{.x0 = 0, .y0 = 0, .bw = 2, .bh = 2}, rgb_color{.r = 20, .g = 40, .b = 60});
  fill_rgba8_block(src, block_rect{.x0 = 2, .y0 = 0, .bw = 2, .bh = 2}, rgb_color{.r = 220, .g = 30, .b = 50});
  fill_rgba8_block(src, block_rect{.x0 = 0, .y0 = 2, .bw = 2, .bh = 2}, rgb_color{.r = 40, .g = 210, .b = 80});
  fill_rgba8_block(src, block_rect{.x0 = 2, .y0 = 2, .bw = 2, .bh = 2}, rgb_color{.r = 180, .g = 190, .b = 200});

  ASSERT_TRUE(convert_rgba8_to_yuv_bt709_limited(conversion_io{.src = &src, .dst = &yuv}).has_value());
  ASSERT_TRUE(convert_yuv_bt709_limited_to_rgba8(conversion_io{.src = &yuv, .dst = &dst}).has_value());

  for (std::size_t i = 0; i < 64U; i += 4U) {
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i], .expected = dst_buf[i]}), kMaxChannelDelta);
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i + 1], .expected = dst_buf[i + 1]}), kMaxChannelDelta);
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i + 2], .expected = dst_buf[i + 2]}), kMaxChannelDelta);
    EXPECT_EQ(dst_buf[i + 3], 255U);
  }
}

TEST(MediaYuv, RoundTripRgbaToNv12ToRgbaWithinChannelTolerance) {
  constexpr int kMaxChannelDelta = 2;
  std::array<std::uint8_t, 64> src_buf{};
  std::array<std::uint8_t, 24> yuv_buf{};
  std::array<std::uint8_t, 64> dst_buf{};

  const frame_desc src{.width = 4, .height = 4, .stride = 16,
                       .format = pixel_format::rgba8,
                       .data = src_buf.data(), .data_bytes = src_buf.size()};
  const frame_desc yuv{.width = 4, .height = 4, .stride = 4,
                       .format = pixel_format::nv12,
                       .data = yuv_buf.data(), .data_bytes = yuv_buf.size()};
  const frame_desc dst{.width = 4, .height = 4, .stride = 16,
                       .format = pixel_format::rgba8,
                       .data = dst_buf.data(), .data_bytes = dst_buf.size()};

  fill_rgba8_block(src, block_rect{.x0 = 0, .y0 = 0, .bw = 2, .bh = 2}, rgb_color{.r = 0, .g = 0, .b = 0});
  fill_rgba8_block(src, block_rect{.x0 = 2, .y0 = 0, .bw = 2, .bh = 2}, rgb_color{.r = 255, .g = 255, .b = 255});
  fill_rgba8_block(src, block_rect{.x0 = 0, .y0 = 2, .bw = 2, .bh = 2}, rgb_color{.r = 10, .g = 120, .b = 240});
  fill_rgba8_block(src, block_rect{.x0 = 2, .y0 = 2, .bw = 2, .bh = 2}, rgb_color{.r = 235, .g = 180, .b = 30});

  ASSERT_TRUE(convert_rgba8_to_yuv_bt709_limited(conversion_io{.src = &src, .dst = &yuv}).has_value());
  ASSERT_TRUE(convert_yuv_bt709_limited_to_rgba8(conversion_io{.src = &yuv, .dst = &dst}).has_value());

  for (std::size_t i = 0; i < 64U; i += 4U) {
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i], .expected = dst_buf[i]}), kMaxChannelDelta);
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i + 1], .expected = dst_buf[i + 1]}), kMaxChannelDelta);
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i + 2], .expected = dst_buf[i + 2]}), kMaxChannelDelta);
    EXPECT_EQ(dst_buf[i + 3], 255U);
  }
}

TEST(MediaYuv, RoundTripRgbaToUyvyToRgbaWithinChannelTolerance) {
  // 4x3 (odd height allowed by 4:2:2 UYVY) with 2x1 solid color pairs.
  constexpr int kMaxChannelDelta = 2;
  std::array<std::uint8_t, 48> src_buf{};
  std::array<std::uint8_t, 24> yuv_buf{};
  std::array<std::uint8_t, 48> dst_buf{};

  const frame_desc src{.width = 4, .height = 3, .stride = 16,
                       .format = pixel_format::rgba8,
                       .data = src_buf.data(), .data_bytes = src_buf.size()};
  const frame_desc yuv{.width = 4, .height = 3, .stride = 8,
                       .format = pixel_format::uyvy,
                       .data = yuv_buf.data(), .data_bytes = yuv_buf.size()};
  const frame_desc dst{.width = 4, .height = 3, .stride = 16,
                       .format = pixel_format::rgba8,
                       .data = dst_buf.data(), .data_bytes = dst_buf.size()};

  fill_rgba8_block(src, block_rect{.x0 = 0, .y0 = 0, .bw = 2, .bh = 1}, rgb_color{.r = 12, .g = 200, .b = 150});
  fill_rgba8_block(src, block_rect{.x0 = 2, .y0 = 0, .bw = 2, .bh = 1}, rgb_color{.r = 240, .g = 60, .b = 90});
  fill_rgba8_block(src, block_rect{.x0 = 0, .y0 = 1, .bw = 4, .bh = 1}, rgb_color{.r = 128, .g = 128, .b = 128});
  fill_rgba8_block(src, block_rect{.x0 = 0, .y0 = 2, .bw = 2, .bh = 1}, rgb_color{.r = 25, .g = 35, .b = 225});
  fill_rgba8_block(src, block_rect{.x0 = 2, .y0 = 2, .bw = 2, .bh = 1}, rgb_color{.r = 210, .g = 220, .b = 40});

  ASSERT_TRUE(convert_rgba8_to_yuv_bt709_limited(conversion_io{.src = &src, .dst = &yuv}).has_value());
  ASSERT_TRUE(convert_yuv_bt709_limited_to_rgba8(conversion_io{.src = &yuv, .dst = &dst}).has_value());

  for (std::size_t i = 0; i < 48U; i += 4U) {
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i], .expected = dst_buf[i]}), kMaxChannelDelta);
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i + 1], .expected = dst_buf[i + 1]}), kMaxChannelDelta);
    EXPECT_LE(abs_diff_u8(u8_pair{.actual = src_buf[i + 2], .expected = dst_buf[i + 2]}), kMaxChannelDelta);
    EXPECT_EQ(dst_buf[i + 3], 255U);
  }
}

TEST(MediaYuv, ConversionNeverWritesOutsideDestinationGuardCanaries) {
  constexpr std::size_t kGuardBytes = 64U;
  constexpr std::uint8_t kCanary = 0xA5U;
  constexpr std::uint32_t kW = 4U;
  constexpr std::uint32_t kH = 4U;
  constexpr std::uint32_t kRgbaStride = 24U;  // padded beyond 16 bytes

  std::vector<std::uint8_t> src_rgba_buf(static_cast<std::size_t>(kRgbaStride) * kH, 90U);
  const frame_desc src_rgba{.width = kW, .height = kH, .stride = kRgbaStride,
                            .format = pixel_format::rgba8,
                            .data = src_rgba_buf.data(),
                            .data_bytes = src_rgba_buf.size()};

  for (const auto fmt :
       {pixel_format::i420, pixel_format::nv12, pixel_format::uyvy}) {
    const std::uint32_t yuv_stride = (fmt == pixel_format::uyvy) ? 12U : 8U;
    const auto yuv_size_res = frame_size_bytes(
        frame_shape_spec{.format = fmt, .width = kW, .height = kH, .stride = yuv_stride});
    ASSERT_TRUE(yuv_size_res.has_value());
    const std::size_t yuv_bytes = yuv_size_res.value();

    std::vector<std::uint8_t> guarded_yuv(yuv_bytes + (2U * kGuardBytes), kCanary);
    const frame_desc dst_yuv{.width = kW, .height = kH, .stride = yuv_stride,
                             .format = fmt,
                             .data = guarded_yuv.data() + kGuardBytes,
                             .data_bytes = yuv_bytes};
    ASSERT_TRUE(convert_rgba8_to_yuv_bt709_limited(
                    conversion_io{.src = &src_rgba, .dst = &dst_yuv})
                    .has_value());
    for (std::size_t i = 0; i < kGuardBytes; ++i) {
      EXPECT_EQ(guarded_yuv[i], kCanary);
      EXPECT_EQ(guarded_yuv[kGuardBytes + yuv_bytes + i], kCanary);
    }

    const std::size_t rgba_bytes = static_cast<std::size_t>(kRgbaStride) * kH;
    std::vector<std::uint8_t> guarded_rgba(rgba_bytes + (2U * kGuardBytes), kCanary);
    const frame_desc dst_rgba{.width = kW, .height = kH, .stride = kRgbaStride,
                              .format = pixel_format::rgba8,
                              .data = guarded_rgba.data() + kGuardBytes,
                              .data_bytes = rgba_bytes};
    ASSERT_TRUE(convert_yuv_bt709_limited_to_rgba8(
                    conversion_io{.src = &dst_yuv, .dst = &dst_rgba})
                    .has_value());
    for (std::size_t i = 0; i < kGuardBytes; ++i) {
      EXPECT_EQ(guarded_rgba[i], kCanary);
      EXPECT_EQ(guarded_rgba[kGuardBytes + rgba_bytes + i], kCanary);
    }
  }
}

TEST(MediaYuv, ConversionRejectsMismatchedDimensionsAndInvalidFormats) {
  std::array<std::uint8_t, 64> buf_a{};
  std::array<std::uint8_t, 64> buf_b{};

  const frame_desc rgba_4x4{.width = 4, .height = 4, .stride = 16,
                            .format = pixel_format::rgba8,
                            .data = buf_a.data(), .data_bytes = buf_a.size()};
  const frame_desc yuv_2x2{.width = 2, .height = 2, .stride = 2,
                           .format = pixel_format::i420,
                           .data = buf_b.data(), .data_bytes = buf_b.size()};
  const auto mismatch = convert_rgba8_to_yuv_bt709_limited(
      conversion_io{.src = &rgba_4x4, .dst = &yuv_2x2});
  ASSERT_FALSE(mismatch.has_value());
  EXPECT_EQ(mismatch.error().code, qcore::media::errors::kDimensionMismatch);

  const frame_desc rgba16_4x4{.width = 4, .height = 4, .stride = 32,
                              .format = pixel_format::rgba16,
                              .data = buf_a.data(), .data_bytes = buf_a.size()};
  const auto bad_fmt = convert_rgba8_to_yuv_bt709_limited(
      conversion_io{.src = &rgba16_4x4, .dst = &yuv_2x2});
  ASSERT_FALSE(bad_fmt.has_value());
  EXPECT_EQ(bad_fmt.error().code, qcore::media::errors::kUnsupportedPixelFormat);

  const auto null_io = convert_yuv_bt709_limited_to_rgba8(
      conversion_io{.src = nullptr, .dst = &rgba_4x4});
  ASSERT_FALSE(null_io.has_value());
  EXPECT_EQ(null_io.error().code, qcore::media::errors::kInvalidArgument);
}

}  // namespace
