// qcore::render — Mercury-class acyclic render graph and bounded LRU tile
// cache (Stage A, portable C++20; zero vendor dependencies).
#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <string>
#include <unordered_map>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::render {

namespace errors {
inline constexpr int kRenderInvalidNode = 16001;
inline constexpr int kRenderCycleDetected = 16002;
inline constexpr int kRenderUnknownNode = 16003;
inline constexpr int kRenderTileBudgetExceeded = 16004;
inline constexpr int kRenderTileNotFound = 16005;
}  // namespace errors

enum class node_kind : std::uint8_t {
  source,
  filter,
  blend,
  transform,
  color_convert,
  output,
};

using node_id = std::uint64_t;

struct render_node {
  node_id id = 0;
  node_kind kind = node_kind::source;
  std::string label;
  std::vector<node_id> inputs;
};

class render_graph {
 public:
  [[nodiscard]] qcore::result<node_id> add_node(node_kind kind,
                                                std::string label);
  [[nodiscard]] qcore::result<void> connect(node_id from_node,
                                            node_id to_node);
  [[nodiscard]] qcore::result<std::vector<node_id>> compile_execution_order()
      const;
  [[nodiscard]] std::size_t node_count() const noexcept {
    return nodes_.size();
  }

 private:
  node_id next_id_ = 1;
  std::vector<render_node> nodes_;
  std::unordered_map<node_id, std::size_t> index_by_id_;
};

struct tile_key {
  std::uint64_t surface_id = 0;
  std::uint32_t tile_x = 0;
  std::uint32_t tile_y = 0;
  std::uint32_t mip_level = 0;

  bool operator==(const tile_key& other) const noexcept = default;
};

struct tile_key_hash {
  std::size_t operator()(const tile_key& key) const noexcept;
};

class tile_cache {
 public:
  explicit tile_cache(std::size_t max_bytes);

  [[nodiscard]] qcore::result<void> put(const tile_key& key,
                                        std::vector<std::uint8_t> data);
  [[nodiscard]] qcore::result<std::vector<std::uint8_t>> get(
      const tile_key& key);
  void invalidate_surface(std::uint64_t surface_id);

  [[nodiscard]] std::size_t current_bytes() const noexcept {
    return current_bytes_;
  }
  [[nodiscard]] std::size_t max_bytes() const noexcept { return max_bytes_; }
  [[nodiscard]] std::size_t tile_count() const noexcept { return entries_.size(); }

 private:
  struct cache_entry {
    tile_key key;
    std::vector<std::uint8_t> data;
  };

  std::size_t max_bytes_ = 0;
  std::size_t current_bytes_ = 0;
  std::list<cache_entry> lru_;
  std::unordered_map<tile_key, std::list<cache_entry>::iterator, tile_key_hash>
      entries_;
};

}  // namespace qcore::render
