#include "detail/first_frame_result.hpp"

#include <algorithm>
#include <utility>

namespace qcore::host::detail {
namespace {

bool is_valid_id(std::string_view id) {
  return id.size() == 32U && std::ranges::all_of(id, [](char character) {
    return (character >= '0' && character <= '9') ||
           (character >= 'a' && character <= 'f');
  });
}

}  // namespace

bool first_frame_result_store::publish(first_frame_result frame,
                                        clock::time_point expires) {
  if (!is_valid_id(frame.id) || frame.width == 0U || frame.height == 0U ||
      frame.png == nullptr || frame.png->empty()) {
    return false;
  }
  entry_ = entry{std::move(frame), expires};
  return true;
}

std::optional<first_frame_result> first_frame_result_store::find(
    std::string_view request_path, clock::time_point now) {
  if (!entry_.has_value()) {
    return std::nullopt;
  }
  if (now >= entry_->expires) {
    clear();
    return std::nullopt;
  }
  constexpr std::string_view prefix = "/results/";
  if (!request_path.starts_with(prefix) ||
      request_path.substr(prefix.size()) != entry_->frame.id) {
    return std::nullopt;
  }
  return entry_->frame;
}

}  // namespace qcore::host::detail
