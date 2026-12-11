#include "qcore/gpu/gpu_device.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qcore/error.hpp"

namespace qcore::gpu {
namespace {

qcore::error make_gpu_error(int code, std::string message) {
  return qcore::error{code, std::move(message), "gpu"};
}

}  // namespace

std::size_t bytes_per_pixel(texture_format format) noexcept {
  switch (format) {
    case texture_format::r8_unorm:
      return 1U;
    case texture_format::rgba8_unorm:
    case texture_format::bgra8_unorm:
      return 4U;
    case texture_format::rgba16_float:
      return 8U;
    case texture_format::rgba32_float:
      return 16U;
  }
  return 0U;
}

qcore::result<std::size_t> compute_surface_bytes(const texture_desc& desc) {
  if (desc.width == 0 || desc.height == 0 ||
      desc.width > kMaxSurfaceDimension ||
      desc.height > kMaxSurfaceDimension) {
    return qcore::result<std::size_t>::err(
        make_gpu_error(errors::kGpuInvalidDescriptor,
                       "surface dimensions must be within 1..16384"));
  }

  const std::size_t bpp = bytes_per_pixel(desc.format);
  if (bpp == 0U) {
    return qcore::result<std::size_t>::err(
        make_gpu_error(errors::kGpuInvalidDescriptor,
                       "unsupported texture format"));
  }

  const std::size_t w = static_cast<std::size_t>(desc.width);
  const std::size_t h = static_cast<std::size_t>(desc.height);
  if (w > std::numeric_limits<std::size_t>::max() / h) {
    return qcore::result<std::size_t>::err(
        make_gpu_error(errors::kGpuInvalidDescriptor,
                       "surface pixel count overflow"));
  }
  const std::size_t pixels = w * h;
  if (pixels > std::numeric_limits<std::size_t>::max() / bpp) {
    return qcore::result<std::size_t>::err(
        make_gpu_error(errors::kGpuInvalidDescriptor,
                       "surface byte size overflow"));
  }
  const std::size_t total = pixels * bpp;
  if (total > kMaxSingleSurfaceBytes) {
    return qcore::result<std::size_t>::err(
        make_gpu_error(errors::kGpuBudgetExceeded,
                       "single surface exceeds 256 MiB cap"));
  }
  return qcore::result<std::size_t>::ok(total);
}

cpu_gpu_device::cpu_gpu_device(std::size_t max_budget_bytes)
    : max_budget_bytes_(max_budget_bytes) {}

budget_snapshot cpu_gpu_device::budget() const noexcept {
  return budget_snapshot{max_budget_bytes_, allocated_bytes_, surfaces_.size()};
}

qcore::result<surface_id> cpu_gpu_device::create_surface(
    const texture_desc& desc) {
  auto bytes_res = compute_surface_bytes(desc);
  if (!bytes_res.has_value()) {
    return qcore::result<surface_id>::err(bytes_res.error());
  }
  const std::size_t bytes = bytes_res.value();
  if (bytes > max_budget_bytes_ ||
      allocated_bytes_ > max_budget_bytes_ - bytes) {
    return qcore::result<surface_id>::err(
        make_gpu_error(errors::kGpuBudgetExceeded,
                       "GPU device memory budget exceeded"));
  }

  surface_entry entry;
  entry.desc = desc;
  entry.pixels.assign(bytes, std::uint8_t{0});

  const surface_id id = next_id_++;
  surfaces_.emplace(id, std::move(entry));
  allocated_bytes_ += bytes;
  return qcore::result<surface_id>::ok(id);
}

qcore::result<void> cpu_gpu_device::upload_surface(
    surface_id id,
    std::span<const std::uint8_t> data) {
  const auto it = surfaces_.find(id);
  if (it == surfaces_.end()) {
    return qcore::result<void>::err(
        make_gpu_error(errors::kGpuResourceNotFound, "surface id not found"));
  }
  if (data.size() != it->second.pixels.size()) {
    return qcore::result<void>::err(
        make_gpu_error(errors::kGpuSizeMismatch,
                       "upload byte count does not match surface size"));
  }
  std::copy(data.begin(), data.end(), it->second.pixels.begin());
  return qcore::result<void>::ok();
}

qcore::result<std::vector<std::uint8_t>> cpu_gpu_device::readback_surface(
    surface_id id) const {
  const auto it = surfaces_.find(id);
  if (it == surfaces_.end()) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        make_gpu_error(errors::kGpuResourceNotFound, "surface id not found"));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(it->second.pixels);
}

qcore::result<void> cpu_gpu_device::destroy_surface(surface_id id) {
  const auto it = surfaces_.find(id);
  if (it == surfaces_.end()) {
    return qcore::result<void>::err(
        make_gpu_error(errors::kGpuResourceNotFound, "surface id not found"));
  }
  allocated_bytes_ -= it->second.pixels.size();
  surfaces_.erase(it);
  return qcore::result<void>::ok();
}

}  // namespace qcore::gpu
