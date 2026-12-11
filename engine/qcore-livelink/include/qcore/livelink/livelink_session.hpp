// qcore::livelink — QASSIMZ Live Link (Adobe Dynamic Link equivalent, Stage A).
// Manages cross-application live composition/asset links, monotonic revision
// tracking, and bounded zero-copy frame handoff descriptors. Pure C++20.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::livelink {

namespace errors {
inline constexpr int kLiveLinkInvalidEndpoint = 19001;
inline constexpr int kLiveLinkSelfLinkRejected = 19002;
inline constexpr int kLiveLinkNotFound = 19003;
inline constexpr int kLiveLinkInvalidHandoff = 19004;
inline constexpr int kLiveLinkRevisionRegression = 19005;
}  // namespace errors

inline constexpr std::uint32_t kMaxFrameDimension = 16384;
inline constexpr std::size_t kMaxHandoffBytes =
    std::size_t{256} * std::size_t{1024} * std::size_t{1024};

enum class link_kind : std::uint8_t {
  composition,
  audio_mix,
  raster_document,
  vector_graphic,
};

using link_id = std::uint64_t;

struct link_endpoint {
  std::string producer_app;
  std::string consumer_app;
  std::string asset_uri;
  link_kind kind = link_kind::composition;
};

struct frame_handoff_desc {
  std::uint64_t revision = 0;
  std::uint64_t frame_index = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::size_t byte_size = 0;
  std::string shared_region_name;
};

struct link_snapshot {
  link_id id = 0;
  link_endpoint endpoint;
  std::uint64_t current_revision = 0;
  std::optional<frame_handoff_desc> latest_handoff;
};

[[nodiscard]] bool is_valid_app_token(std::string_view token) noexcept;

class livelink_session {
 public:
  [[nodiscard]] qcore::result<link_id> create_link(link_endpoint endpoint);
  [[nodiscard]] qcore::result<void> publish_handoff(
      link_id id,
      frame_handoff_desc handoff);
  [[nodiscard]] qcore::result<link_snapshot> get_link(link_id id) const;
  [[nodiscard]] qcore::result<void> close_link(link_id id);

  [[nodiscard]] std::vector<link_id> links_for_consumer(
      std::string_view consumer_app) const;
  [[nodiscard]] std::size_t active_link_count() const noexcept {
    return links_.size();
  }

 private:
  link_id next_id_ = 1;
  std::vector<link_snapshot> links_;
};

}  // namespace qcore::livelink
