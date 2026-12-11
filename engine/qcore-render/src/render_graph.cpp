#include "qcore/render/render_graph.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <queue>
#include <string>
#include <utility>
#include <vector>

#include "qcore/error.hpp"

namespace qcore::render {
namespace {

qcore::error make_render_error(int code, std::string message) {
  return qcore::error{code, std::move(message), "render"};
}

}  // namespace

qcore::result<node_id> render_graph::add_node(node_kind kind,
                                              std::string label) {
  if (label.empty()) {
    return qcore::result<node_id>::err(
        make_render_error(errors::kRenderInvalidNode,
                          "render node label must not be empty"));
  }
  const node_id id = next_id_++;
  const std::size_t idx = nodes_.size();
  nodes_.push_back(render_node{id, kind, std::move(label), {}});
  index_by_id_.emplace(id, idx);
  return qcore::result<node_id>::ok(id);
}

qcore::result<void> render_graph::connect(node_id from_node, node_id to_node) {
  if (from_node == to_node) {
    return qcore::result<void>::err(
        make_render_error(errors::kRenderCycleDetected,
                          "self-loop is not allowed in render graph"));
  }
  if (!index_by_id_.contains(from_node) || !index_by_id_.contains(to_node)) {
    return qcore::result<void>::err(
        make_render_error(errors::kRenderUnknownNode,
                          "cannot connect unknown render node"));
  }

  auto& target_inputs = nodes_[index_by_id_.at(to_node)].inputs;
  if (std::find(target_inputs.begin(), target_inputs.end(), from_node) ==
      target_inputs.end()) {
    target_inputs.push_back(from_node);
  }
  return qcore::result<void>::ok();
}

qcore::result<std::vector<node_id>> render_graph::compile_execution_order()
    const {
  const std::size_t count = nodes_.size();
  std::vector<std::size_t> in_degree(count, 0U);
  std::vector<std::vector<std::size_t>> dependents(count);

  for (std::size_t dst_idx = 0; dst_idx < count; ++dst_idx) {
    for (const node_id src_id : nodes_[dst_idx].inputs) {
      const std::size_t src_idx = index_by_id_.at(src_id);
      dependents[src_idx].push_back(dst_idx);
      ++in_degree[dst_idx];
    }
  }

  std::queue<std::size_t> ready;
  for (std::size_t i = 0; i < count; ++i) {
    if (in_degree[i] == 0U) {
      ready.push(i);
    }
  }

  std::vector<node_id> order;
  order.reserve(count);
  while (!ready.empty()) {
    const std::size_t cur = ready.front();
    ready.pop();
    order.push_back(nodes_[cur].id);
    for (const std::size_t next : dependents[cur]) {
      --in_degree[next];
      if (in_degree[next] == 0U) {
        ready.push(next);
      }
    }
  }

  if (order.size() != count) {
    return qcore::result<std::vector<node_id>>::err(
        make_render_error(errors::kRenderCycleDetected,
                          "cycle detected in render graph"));
  }
  return qcore::result<std::vector<node_id>>::ok(std::move(order));
}

std::size_t tile_key_hash::operator()(const tile_key& key) const noexcept {
  std::size_t h = static_cast<std::size_t>(key.surface_id);
  h ^= static_cast<std::size_t>(key.tile_x) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
  h ^= static_cast<std::size_t>(key.tile_y) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
  h ^= static_cast<std::size_t>(key.mip_level) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
  return h;
}

tile_cache::tile_cache(std::size_t max_bytes) : max_bytes_(max_bytes) {}

qcore::result<void> tile_cache::put(const tile_key& key,
                                    std::vector<std::uint8_t> data) {
  const std::size_t incoming = data.size();
  if (incoming > max_bytes_) {
    return qcore::result<void>::err(
        make_render_error(errors::kRenderTileBudgetExceeded,
                          "single tile exceeds cache budget"));
  }

  const auto existing = entries_.find(key);
  if (existing != entries_.end()) {
    current_bytes_ -= existing->second->data.size();
    lru_.erase(existing->second);
    entries_.erase(existing);
  }

  while (!lru_.empty() && current_bytes_ + incoming > max_bytes_) {
    const auto& victim = lru_.back();
    current_bytes_ -= victim.data.size();
    entries_.erase(victim.key);
    lru_.pop_back();
  }

  lru_.push_front(cache_entry{key, std::move(data)});
  entries_.emplace(key, lru_.begin());
  current_bytes_ += incoming;
  return qcore::result<void>::ok();
}

qcore::result<std::vector<std::uint8_t>> tile_cache::get(const tile_key& key) {
  const auto it = entries_.find(key);
  if (it == entries_.end()) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        make_render_error(errors::kRenderTileNotFound, "tile not in cache"));
  }
  lru_.splice(lru_.begin(), lru_, it->second);
  return qcore::result<std::vector<std::uint8_t>>::ok(it->second->data);
}

void tile_cache::invalidate_surface(std::uint64_t surface_id) {
  for (auto it = lru_.begin(); it != lru_.end();) {
    if (it->key.surface_id == surface_id) {
      current_bytes_ -= it->data.size();
      entries_.erase(it->key);
      it = lru_.erase(it);
    } else {
      ++it;
    }
  }
}

}  // namespace qcore::render
