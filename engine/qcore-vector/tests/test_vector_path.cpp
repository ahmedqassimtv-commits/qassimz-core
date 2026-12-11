#include <gtest/gtest.h>

#include <limits>

#include "qcore/vector/vector_path.hpp"

namespace {

TEST(VectorPath, BuildsRectAndComputesExactBounds) {
  auto rect_res = qcore::vector::vector_path::make_rect(10.0, 20.0, 100.0, 50.0);
  ASSERT_TRUE(rect_res.has_value());
  EXPECT_EQ(rect_res.value().segment_count(), 5U);

  auto bounds = rect_res.value().compute_bounds();
  ASSERT_TRUE(bounds.has_value());
  EXPECT_DOUBLE_EQ(bounds.value().min_x, 10.0);
  EXPECT_DOUBLE_EQ(bounds.value().min_y, 20.0);
  EXPECT_DOUBLE_EQ(bounds.value().max_x, 110.0);
  EXPECT_DOUBLE_EQ(bounds.value().max_y, 70.0);
  EXPECT_DOUBLE_EQ(bounds.value().width(), 100.0);
  EXPECT_DOUBLE_EQ(bounds.value().height(), 50.0);
}

TEST(VectorPath, SerializesRectToDeterministicSvgPathData) {
  auto rect_res = qcore::vector::vector_path::make_rect(0.0, 0.0, 40.0, 20.0);
  ASSERT_TRUE(rect_res.has_value());
  EXPECT_EQ(rect_res.value().to_svg_path_data(),
            "M 0 0 L 40 0 L 40 20 L 0 20 Z");
}

TEST(VectorPath, SerializesCubicBezierCurveAndComputesControlBounds) {
  qcore::vector::vector_path path;
  ASSERT_TRUE(path.move_to({0.0, 0.0}).has_value());
  ASSERT_TRUE(path.cubic_to({10.0, 30.0}, {40.0, -10.0}, {50.0, 20.0}).has_value());

  EXPECT_EQ(path.to_svg_path_data(), "M 0 0 C 10 30 40 -10 50 20");
  auto bounds = path.compute_bounds();
  ASSERT_TRUE(bounds.has_value());
  EXPECT_DOUBLE_EQ(bounds.value().min_x, 0.0);
  EXPECT_DOUBLE_EQ(bounds.value().min_y, -10.0);
  EXPECT_DOUBLE_EQ(bounds.value().max_x, 50.0);
  EXPECT_DOUBLE_EQ(bounds.value().max_y, 30.0);
}

TEST(VectorPath, RejectsNonFiniteCoordinates) {
  const double nan_val = std::numeric_limits<double>::quiet_NaN();
  const double inf_val = std::numeric_limits<double>::infinity();

  qcore::vector::vector_path path;
  auto bad_move = path.move_to({nan_val, 0.0});
  ASSERT_FALSE(bad_move.has_value());
  EXPECT_EQ(bad_move.error().code,
            qcore::vector::errors::kVectorInvalidCoordinate);

  ASSERT_TRUE(path.move_to({0.0, 0.0}).has_value());
  auto bad_line = path.line_to({inf_val, 1.0});
  ASSERT_FALSE(bad_line.has_value());
  EXPECT_EQ(bad_line.error().code,
            qcore::vector::errors::kVectorInvalidCoordinate);
}

TEST(VectorPath, RejectsOperationsOnEmptyPath) {
  qcore::vector::vector_path path;
  EXPECT_TRUE(path.empty());

  auto line = path.line_to({1.0, 1.0});
  ASSERT_FALSE(line.has_value());
  EXPECT_EQ(line.error().code, qcore::vector::errors::kVectorEmptyPath);

  auto close = path.close();
  ASSERT_FALSE(close.has_value());
  EXPECT_EQ(close.error().code, qcore::vector::errors::kVectorEmptyPath);

  auto bounds = path.compute_bounds();
  ASSERT_FALSE(bounds.has_value());
  EXPECT_EQ(bounds.error().code, qcore::vector::errors::kVectorEmptyPath);
}

TEST(VectorPath, RejectsInvalidRectDimensions) {
  auto zero_w = qcore::vector::vector_path::make_rect(0.0, 0.0, 0.0, 10.0);
  ASSERT_FALSE(zero_w.has_value());
  EXPECT_EQ(zero_w.error().code,
            qcore::vector::errors::kVectorInvalidDimension);

  auto neg_h = qcore::vector::vector_path::make_rect(0.0, 0.0, 10.0, -5.0);
  ASSERT_FALSE(neg_h.has_value());
  EXPECT_EQ(neg_h.error().code,
            qcore::vector::errors::kVectorInvalidDimension);
}

}  // namespace
