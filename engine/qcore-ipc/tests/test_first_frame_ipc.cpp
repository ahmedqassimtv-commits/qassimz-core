#include <gtest/gtest.h>

#include <array>
#include <cstdint>

#include "qcore/ipc/first_frame.hpp"

namespace {
using namespace qcore::ipc;

TEST(FirstFrameIpc, GrantRoundTripsAndHasNoFilePath) {
  constexpr first_frame_grant granted{0x1234U, 0xabcdefU};
  const auto bytes = encode_first_frame_grant(granted);
  const std::array<std::uint8_t, 16> expected{
      0x34, 0x12, 0, 0, 0, 0, 0, 0, 0xef, 0xcd, 0xab, 0, 0, 0, 0, 0};
  EXPECT_EQ(bytes, expected);
  const auto restored = parse_first_frame_grant(bytes);
  if (!restored.has_value()) {
    ADD_FAILURE() << "the grant did not parse back";
    return;
  }
  EXPECT_EQ(restored->input_handle, granted.input_handle);
  EXPECT_EQ(restored->output_section, granted.output_section);
}

TEST(FirstFrameIpc, RefusesPseudoHandlesAliasesAndWrongSizes) {
  EXPECT_FALSE(parse_first_frame_grant(encode_first_frame_grant({0U, 8U})));
  EXPECT_FALSE(parse_first_frame_grant(encode_first_frame_grant({4U, 4U})));
  EXPECT_FALSE(parse_first_frame_grant(encode_first_frame_grant({4U, ~std::uint64_t{0}})));
  EXPECT_FALSE(parse_first_frame_grant(std::array<std::uint8_t, 17>{}));
}

TEST(FirstFrameIpc, ReplyIsBoundedBeforeMapping) {
  const auto r = parse_first_frame_reply(encode_first_frame_reply({64U, 48U, 1234U}));
  if (!r.has_value()) {
    ADD_FAILURE() << "the reply did not parse";
    return;
  }
  EXPECT_EQ(r->width, 64U);
  EXPECT_EQ(r->height, 48U);
  EXPECT_EQ(r->png_size, 1234U);
  EXPECT_FALSE(parse_first_frame_reply(encode_first_frame_reply({0U, 48U, 1234U})));
  EXPECT_FALSE(parse_first_frame_reply(encode_first_frame_reply({64U, 1930U, 1234U})));
  EXPECT_FALSE(parse_first_frame_reply(
      encode_first_frame_reply({64U, 48U, kFirstFrameOutputCapacity + 1U})));
  EXPECT_FALSE(parse_first_frame_reply(std::array<std::uint8_t, 11>{}));
}
}  // namespace
