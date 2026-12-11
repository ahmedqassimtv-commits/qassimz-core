#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "qcore/render/render_graph.hpp"

namespace {

TEST(RenderGraph, CompilesAcyclicPipelineInTopologicalOrder) {
  qcore::render::render_graph graph;
  auto src = graph.add_node(qcore::render::node_kind::source, "psd_layer_0");
  auto blur = graph.add_node(qcore::render::node_kind::filter, "gaussian_blur");
  auto out = graph.add_node(qcore::render::node_kind::output, "canvas_present");
  ASSERT_TRUE(src.has_value());
  ASSERT_TRUE(blur.has_value());
  ASSERT_TRUE(out.has_value());

  ASSERT_TRUE(graph.connect(src.value(), blur.value()).has_value());
  ASSERT_TRUE(graph.connect(blur.value(), out.value()).has_value());

  auto order = graph.compile_execution_order();
  ASSERT_TRUE(order.has_value());
  ASSERT_EQ(order.value().size(), 3U);
  EXPECT_EQ(order.value()[0], src.value());
  EXPECT_EQ(order.value()[1], blur.value());
  EXPECT_EQ(order.value()[2], out.value());
}

TEST(RenderGraph, RejectsCyclesAndSelfLoops) {
  qcore::render::render_graph graph;
  auto a = graph.add_node(qcore::render::node_kind::filter, "node_a");
  auto b = graph.add_node(qcore::render::node_kind::filter, "node_b");
  ASSERT_TRUE(a.has_value());
  ASSERT_TRUE(b.has_value());

  auto self_loop = graph.connect(a.value(), a.value());
  ASSERT_FALSE(self_loop.has_value());
  EXPECT_EQ(self_loop.error().code, qcore::render::errors::kRenderCycleDetected);

  ASSERT_TRUE(graph.connect(a.value(), b.value()).has_value());
  ASSERT_TRUE(graph.connect(b.value(), a.value()).has_value());

  auto order = graph.compile_execution_order();
  ASSERT_FALSE(order.has_value());
  EXPECT_EQ(order.error().code, qcore::render::errors::kRenderCycleDetected);
}

TEST(RenderGraph, RejectsEmptyLabelAndUnknownNodeConnections) {
  qcore::render::render_graph graph;
  auto empty = graph.add_node(qcore::render::node_kind::source, "");
  ASSERT_FALSE(empty.has_value());
  EXPECT_EQ(empty.error().code, qcore::render::errors::kRenderInvalidNode);

  auto bad_edge = graph.connect(1U, 2U);
  ASSERT_FALSE(bad_edge.has_value());
  EXPECT_EQ(bad_edge.error().code, qcore::render::errors::kRenderUnknownNode);
}

TEST(RenderGraph, TileCacheEvictsLeastRecentlyUsedUnderBudget) {
  qcore::render::tile_cache cache(128U);
  const qcore::render::tile_key k1{1U, 0U, 0U, 0U};
  const qcore::render::tile_key k2{1U, 1U, 0U, 0U};
  const qcore::render::tile_key k3{1U, 2U, 0U, 0U};

  ASSERT_TRUE(cache.put(k1, std::vector<std::uint8_t>(64U, 1U)).has_value());
  ASSERT_TRUE(cache.put(k2, std::vector<std::uint8_t>(64U, 2U)).has_value());
  // Touch k1 so k2 becomes the least recently used entry.
  ASSERT_TRUE(cache.get(k1).has_value());

  ASSERT_TRUE(cache.put(k3, std::vector<std::uint8_t>(64U, 3U)).has_value());
  EXPECT_EQ(cache.current_bytes(), 128U);
  EXPECT_TRUE(cache.get(k1).has_value());
  EXPECT_FALSE(cache.get(k2).has_value());
  EXPECT_TRUE(cache.get(k3).has_value());
}

TEST(RenderGraph, TileCacheInvalidatesOnlyTargetSurface) {
  qcore::render::tile_cache cache(256U);
  const qcore::render::tile_key s1{10U, 0U, 0U, 0U};
  const qcore::render::tile_key s2{20U, 0U, 0U, 0U};

  ASSERT_TRUE(cache.put(s1, std::vector<std::uint8_t>(64U, 0xAAU)).has_value());
  ASSERT_TRUE(cache.put(s2, std::vector<std::uint8_t>(64U, 0xBBU)).has_value());

  cache.invalidate_surface(10U);
  EXPECT_EQ(cache.tile_count(), 1U);
  EXPECT_EQ(cache.current_bytes(), 64U);
  EXPECT_FALSE(cache.get(s1).has_value());
  EXPECT_TRUE(cache.get(s2).has_value());
}

TEST(RenderGraph, TileCacheRejectsOversizedSingleTile) {
  qcore::render::tile_cache cache(64U);
  const qcore::render::tile_key k{1U, 0U, 0U, 0U};
  auto res = cache.put(k, std::vector<std::uint8_t>(128U, 0xFFU));
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::render::errors::kRenderTileBudgetExceeded);
}

}  // namespace
