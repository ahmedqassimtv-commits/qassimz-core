#include "qcore/livelink/livelink_session.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/error.hpp"

namespace qcore::livelink {
namespace {

qcore::error make_livelink_error(int code, std::string message) {
  return qcore::error{code, std::move(message), "livelink"};
}

}  // namespace

bool is_valid_app_token(std::string_view token) noexcept {
  if (token.empty()) {
    return false;
  }
  for (const char ch : token) {
    const bool lower = (ch >= 'a' && ch <= 'z');
    const bool digit = (ch >= '0' && ch <= '9');
    if (!lower && !digit && ch != '-') {
      return false;
    }
  }
  return true;
}

qcore::result<link_id> livelink_session::create_link(link_endpoint endpoint) {
  if (!is_valid_app_token(endpoint.producer_app) ||
      !is_valid_app_token(endpoint.consumer_app) ||
      endpoint.asset_uri.empty()) {
    return qcore::result<link_id>::err(make_livelink_error(
        errors::kLiveLinkInvalidEndpoint,
        "producer_app, consumer_app, and asset_uri must be valid"));
  }
  if (endpoint.producer_app == endpoint.consumer_app) {
    return qcore::result<link_id>::err(make_livelink_error(
        errors::kLiveLinkSelfLinkRejected,
        "producer_app and consumer_app must be distinct applications"));
  }

  const link_id id = next_id_++;
  link_snapshot snap;
  snap.id = id;
  snap.endpoint = std::move(endpoint);
  snap.current_revision = 0U;
  links_.push_back(std::move(snap));
  return qcore::result<link_id>::ok(id);
}

qcore::result<void> livelink_session::publish_handoff(
    link_id id,
    frame_handoff_desc handoff) {
  link_snapshot* target = nullptr;
  for (link_snapshot& item : links_) {
    if (item.id == id) {
      target = &item;
      break;
    }
  }
  if (target == nullptr) {
    return qcore::result<void>::err(make_livelink_error(
        errors::kLiveLinkNotFound, "live link id not found"));
  }

  if (handoff.width == 0U || handoff.height == 0U ||
      handoff.width > kMaxFrameDimension ||
      handoff.height > kMaxFrameDimension || handoff.byte_size == 0U ||
      handoff.byte_size > kMaxHandoffBytes ||
      handoff.shared_region_name.empty()) {
    return qcore::result<void>::err(make_livelink_error(
        errors::kLiveLinkInvalidHandoff,
        "frame handoff dimensions, byte_size, or shared_region_name invalid"));
  }

  if (handoff.revision <= target->current_revision) {
    return qcore::result<void>::err(make_livelink_error(
        errors::kLiveLinkRevisionRegression,
        "handoff revision must strictly increase"));
  }

  target->current_revision = handoff.revision;
  target->latest_handoff = std::move(handoff);
  return qcore::result<void>::ok();
}

qcore::result<link_snapshot> livelink_session::get_link(link_id id) const {
  for (const link_snapshot& item : links_) {
    if (item.id == id) {
      return qcore::result<link_snapshot>::ok(item);
    }
  }
  return qcore::result<link_snapshot>::err(
      make_livelink_error(errors::kLiveLinkNotFound, "live link id not found"));
}

qcore::result<void> livelink_session::close_link(link_id id) {
  for (auto it = links_.begin(); it != links_.end(); ++it) {
    if (it->id == id) {
      links_.erase(it);
      return qcore::result<void>::ok();
    }
  }
  return qcore::result<void>::err(
      make_livelink_error(errors::kLiveLinkNotFound, "live link id not found"));
}

std::vector<link_id> livelink_session::links_for_consumer(
    std::string_view consumer_app) const {
  std::vector<link_id> matches;
  for (const link_snapshot& item : links_) {
    if (item.endpoint.consumer_app == consumer_app) {
      matches.push_back(item.id);
    }
  }
  return matches;
}

}  // namespace qcore::livelink
