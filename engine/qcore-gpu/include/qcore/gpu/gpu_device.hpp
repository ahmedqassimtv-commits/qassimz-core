// qcore::gpu — portable GPU device, texture surface, and budget contract
// (Stage A: CPU reference backend for headless Linux/Windows CI; D3D11/D3D12
// backends plug in behind this contract in Stage B). Pure C++20.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::gpu {

namespace errors {
inline constexpr int kGpuInvalidDescriptor = 15001;
inline constexpr int kGpuBudgetExceeded = 15002;
inline constexpr int kGpuResourceNotFound = 15003;
inline constexpr int kGpuSizeMismatch = 15004;
inline constexpr int kGpuUnsupportedBackend = 15005;
}  // namespace errors

inline constexpr std::uint32_t kMaxSurfaceDimension = 16384;
inline constexpr std::size_t kMaxSingleSurfaceBytes =
    std::size_t{256} * std::size_t{1024} * std::size_t{1024};  // 256 MiB cap per surface.

enum class backend_kind : std::uint8_t {
  cpu_fallback,
  d3d11,
  d3d12,
};

enum class texture_format : std::uint8_t {
  r8_unorm,
  rgba8_unorm,
  bgra8_unorm,
  rgba16_float,
  rgba32_float,
};

struct texture_desc {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  texture_format format = texture_format::rgba8_unorm;
};

struct budget_snapshot {
  std::size_t max_bytes = 0;
  std::size_t allocated_bytes = 0;
  std::size_t active_surfaces = 0;
};

using surface_id = std::uint64_t;

[[nodiscard]] std::size_t bytes_per_pixel(texture_format format) noexcept;
[[nodiscard]] qcore::result<std::size_t> compute_surface_bytes(
    const texture_desc& desc);

class cpu_gpu_device {
 public:
  explicit cpu_gpu_device(std::size_t max_budget_bytes);

  [[nodiscard]] backend_kind kind() const noexcept {
    return backend_kind::cpu_fallback;
  }
  [[nodiscard]] budget_snapshot budget() const noexcept;

  [[nodiscard]] qcore::result<surface_id> create_surface(
      const texture_desc& desc);
  [[nodiscard]] qcore::result<void> upload_surface(
      surface_id id,
      std::span<const std::uint8_t> data);
  [[nodiscard]] qcore::result<std::vector<std::uint8_t>> readback_surface(
      surface_id id) const;
  [[nodiscard]] qcore::result<void> destroy_surface(surface_id id);

 private:
  struct surface_entry {
    texture_desc desc;
    std::vector<std::uint8_t> pixels;
  };

  std::size_t max_budget_bytes_ = 0;
  std::size_t allocated_bytes_ = 0;
  surface_id next_id_ = 1;
  std::unordered_map<surface_id, surface_entry> surfaces_;
};

}  // namespace qcore::gpu
