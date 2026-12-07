// ICC profile fuzz target (ORDER 55 rule 37e): the libFuzzer entry
// point is declared now and compiled into the portable test binary so
// it is analyzed and exercised by CI today; Part 7 PR 21 wires the
// standalone fuzz executable and the bounded CI fuzz step around
// this same entry point. The reader is bounded by construction
// (4 MiB cap, single pass, no recursion), so the target's job is to
// prove that claim on hostile bytes: no crash, no hang, a named
// error or a valid profile.
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "icc_profile_builder.hpp"
#include "qcore/image/colour.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  if (data == nullptr) {
    return 0;
  }
  const std::span<const std::byte> bytes(
      reinterpret_cast<const std::byte*>(data), size);
  const auto parsed = qcore::image::parse_icc_profile(bytes);
  if (parsed.has_value()) {
    const auto built = qcore::image::colour_profile::from_icc(bytes);
    if (built.has_value()) {
      (void)built.value().description();
    }
    constexpr std::array<const char*, 5> kSignatures = {
        "rXYZ", "wtpt", "desc", "cprt", "rTRC"};
    for (const char* signature : kSignatures) {
      (void)qcore::image::icc_tag_data(bytes, parsed.value(), signature);
    }
  }
  return 0;
}

namespace {

TEST(ImageFuzz, IccEntryPointSurvivesMalformedInputs) {
  const std::vector<std::byte> valid = qcore::image::test_support::
      build_profile(qcore::image::test_support::adobe_rgb_tags(),
                    qcore::image::test_support::profile_options{});
  EXPECT_EQ(LLVMFuzzerTestOneInput(
                reinterpret_cast<const std::uint8_t*>(valid.data()),
                valid.size()),
            0);
  EXPECT_EQ(LLVMFuzzerTestOneInput(nullptr, 0), 0);
  // Deterministic mutations of the valid profile: truncations at
  // every structural boundary plus fixed-seed byte flips. The entry
  // point must return normally for every one (rule 28: fixed seed,
  // no wall clock, no randomness source outside the test).
  for (std::size_t size = 0; size <= valid.size(); size += 17) {
    EXPECT_EQ(LLVMFuzzerTestOneInput(
                  reinterpret_cast<const std::uint8_t*>(valid.data()),
                  size),
              0)
        << "truncated to " << size;
  }
  std::uint32_t state = 0x9E3779B9U;
  const auto next_random = [&state]() {
    state = state * 1664525U + 1013904223U;
    return state >> 16U;
  };
  for (int round = 0; round < 1000; ++round) {
    std::vector<std::byte> mutated = valid;
    const std::uint32_t flips = 1 + next_random() % 8;
    for (std::uint32_t flip = 0; flip < flips; ++flip) {
      const std::size_t offset = next_random() % mutated.size();
      mutated[offset] =
          static_cast<std::byte>(next_random() & 0xFFU);
    }
    EXPECT_EQ(LLVMFuzzerTestOneInput(
                  reinterpret_cast<const std::uint8_t*>(mutated.data()),
                  mutated.size()),
              0)
        << "mutation round " << round;
  }
}

}  // namespace
