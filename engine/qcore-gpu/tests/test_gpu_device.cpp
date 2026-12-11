#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "qcore/gpu/gpu_device.hpp"

namespace {

TEST(GpuDevice, ComputesBytesPerPixelAndSurfaceSize) {
  EXPECT_EQ(qcore::gpu::bytes_per_pixel(qcore::gpu::texture_format::r8_unorm),
            1U);
  EXPECT_EQ(
      qcore::gpu::bytes_per_pixel(qcore::gpu::texture_format::rgba8_unorm), 4U);
  EXPECT_EQ(
      qcore::gpu::bytes_per_pixel(qcore::gpu::texture_format::rgba16_float),
      8U);
  EXPECT_EQ(
      qcore::gpu::bytes_per_pixel(qcore::gpu::texture_format::rgba32_float),
      16U);

  const qcore::gpu::texture_desc desc{64, 32,
                                      qcore::gpu::texture_format::rgba8_unorm};
  auto bytes = qcore::gpu::compute_surface_bytes(desc);
  ASSERT_TRUE(bytes.has_value());
  EXPECT_EQ(bytes.value(), 64U * 32U * 4U);
}

TEST(GpuDevice, RejectsZeroAndOversizedDimensions) {
  auto zero_w = qcore::gpu::compute_surface_bytes(
      {0, 64, qcore::gpu::texture_format::rgba8_unorm});
  ASSERT_FALSE(zero_w.has_value());
  EXPECT_EQ(zero_w.error().code, qcore::gpu::errors::kGpuInvalidDescriptor);

  auto huge = qcore::gpu::compute_surface_bytes(
      {20000, 64, qcore::gpu::texture_format::rgba8_unorm});
  ASSERT_FALSE(huge.has_value());
  EXPECT_EQ(huge.error().code, qcore::gpu::errors::kGpuInvalidDescriptor);
}

TEST(GpuDevice, RejectsSingleSurfaceAbove256MiBCap) {
  const qcore::gpu::texture_desc huge_hdr{
      8192, 4096, qcore::gpu::texture_format::rgba32_float};
  auto res = qcore::gpu::compute_surface_bytes(huge_hdr);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::gpu::errors::kGpuBudgetExceeded);
}

TEST(GpuDevice, CreatesUploadsAndReadsBackSurface) {
  qcore::gpu::cpu_gpu_device device(std::size_t{1024} * std::size_t{1024});
  EXPECT_EQ(device.kind(), qcore::gpu::backend_kind::cpu_fallback);

  auto id_res =
      device.create_surface({4, 4, qcore::gpu::texture_format::rgba8_unorm});
  ASSERT_TRUE(id_res.has_value());

  std::vector<std::uint8_t> pixels(64U, 0xABU);
  ASSERT_TRUE(device.upload_surface(id_res.value(), pixels).has_value());

  auto readback = device.readback_surface(id_res.value());
  ASSERT_TRUE(readback.has_value());
  EXPECT_EQ(readback.value(), pixels);
}

TEST(GpuDevice, EnforcesDeviceMemoryBudgetAndReclaimsOnDestroy) {
  qcore::gpu::cpu_gpu_device device(128U);

  auto s1 =
      device.create_surface({4, 4, qcore::gpu::texture_format::rgba8_unorm});
  ASSERT_TRUE(s1.has_value());
  EXPECT_EQ(device.budget().allocated_bytes, 64U);
  EXPECT_EQ(device.budget().active_surfaces, 1U);

  auto s2 =
      device.create_surface({4, 4, qcore::gpu::texture_format::rgba8_unorm});
  ASSERT_TRUE(s2.has_value());
  EXPECT_EQ(device.budget().allocated_bytes, 128U);

  auto s3 =
      device.create_surface({4, 4, qcore::gpu::texture_format::rgba8_unorm});
  ASSERT_FALSE(s3.has_value());
  EXPECT_EQ(s3.error().code, qcore::gpu::errors::kGpuBudgetExceeded);

  ASSERT_TRUE(device.destroy_surface(s1.value()).has_value());
  EXPECT_EQ(device.budget().allocated_bytes, 64U);
  EXPECT_EQ(device.budget().active_surfaces, 1U);

  auto s4 =
      device.create_surface({4, 4, qcore::gpu::texture_format::rgba8_unorm});
  ASSERT_TRUE(s4.has_value());
}

TEST(GpuDevice, RejectsUploadSizeMismatch) {
  qcore::gpu::cpu_gpu_device device(1024U);
  auto s1 =
      device.create_surface({2, 2, qcore::gpu::texture_format::rgba8_unorm});
  ASSERT_TRUE(s1.has_value());

  std::vector<std::uint8_t> wrong_size(8U, 0x01U);
  auto up = device.upload_surface(s1.value(), wrong_size);
  ASSERT_FALSE(up.has_value());
  EXPECT_EQ(up.error().code, qcore::gpu::errors::kGpuSizeMismatch);
}

TEST(GpuDevice, RejectsUnknownSurfaceIds) {
  qcore::gpu::cpu_gpu_device device(1024U);
  std::vector<std::uint8_t> data(16U, 0x00U);

  auto up = device.upload_surface(999U, data);
  ASSERT_FALSE(up.has_value());
  EXPECT_EQ(up.error().code, qcore::gpu::errors::kGpuResourceNotFound);

  auto rb = device.readback_surface(999U);
  ASSERT_FALSE(rb.has_value());
  EXPECT_EQ(rb.error().code, qcore::gpu::errors::kGpuResourceNotFound);

  auto del = device.destroy_surface(999U);
  ASSERT_FALSE(del.has_value());
  EXPECT_EQ(del.error().code, qcore::gpu::errors::kGpuResourceNotFound);
}

TEST(GpuDevice, RejectsDoubleDestroy) {
  qcore::gpu::cpu_gpu_device device(1024U);
  auto s1 =
      device.create_surface({2, 2, qcore::gpu::texture_format::r8_unorm});
  ASSERT_TRUE(s1.has_value());
  ASSERT_TRUE(device.destroy_surface(s1.value()).has_value());

  auto second = device.destroy_surface(s1.value());
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code, qcore::gpu::errors::kGpuResourceNotFound);
}

}  // namespace
