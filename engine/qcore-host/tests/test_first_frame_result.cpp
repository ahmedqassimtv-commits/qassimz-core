#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../src/detail/first_frame_result.hpp"

namespace {
using qcore::host::detail::first_frame_result;
using qcore::host::detail::first_frame_result_store;
constexpr std::string_view kFrameId = "0123456789abcdef0123456789abcdef";
constexpr std::string_view kResultPath = "/results/0123456789abcdef0123456789abcdef";
constexpr auto kNow = first_frame_result_store::clock::time_point{};
constexpr auto kExpires = kNow + std::chrono::seconds{30};

first_frame_result make_frame() {
  auto bytes = std::make_shared<const std::vector<std::uint8_t>>(3U, 42U);
  return first_frame_result{std::string(kFrameId), 64U, 48U, bytes};
}

TEST(FirstFrameResult, ServesOnlyTheRegisteredExactPath) {
  first_frame_result_store store;
  EXPECT_FALSE(store.find(kResultPath, kNow).has_value());
  ASSERT_TRUE(store.publish(make_frame(), kExpires));
  const auto frame = store.find(kResultPath, kNow);
  if (!frame.has_value()) {
    ADD_FAILURE() << "the registered path did not resolve";
    return;
  }
  EXPECT_EQ(frame->width, 64U);
  EXPECT_EQ(frame->height, 48U);
  EXPECT_EQ(*frame->png, std::vector<std::uint8_t>(3U, 42U));
  EXPECT_FALSE(store.find(std::string(kResultPath) + "?x=1", kNow).has_value());
  EXPECT_FALSE(store.find("/results/00000000000000000000000000000000", kNow).has_value());
}

TEST(FirstFrameResult, ExpiryDoesNotInvalidateAnInFlightResponse) {
  first_frame_result_store store;
  ASSERT_TRUE(store.publish(make_frame(), kExpires));
  const auto held = store.find(kResultPath, kNow);
  if (!held.has_value()) {
    ADD_FAILURE() << "the response was dropped when it expired mid-flight";
    return;
  }
  EXPECT_FALSE(store.find(kResultPath, kExpires).has_value());
  EXPECT_EQ(*held->png, std::vector<std::uint8_t>(3U, 42U));
}

TEST(FirstFrameResult, RefusesIncompletePublicationAndClearsOnSessionEnd) {
  first_frame_result_store store;
  auto incomplete = make_frame();
  incomplete.png.reset();
  EXPECT_FALSE(store.publish(incomplete, kExpires));
  EXPECT_FALSE(store.find(kResultPath, kNow).has_value());
  ASSERT_TRUE(store.publish(make_frame(), kExpires));
  store.clear();
  EXPECT_FALSE(store.find(kResultPath, kNow).has_value());
}
}  // namespace
