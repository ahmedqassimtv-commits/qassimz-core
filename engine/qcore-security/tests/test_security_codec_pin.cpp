// Codec pin policy (REG-267): the digest set and the per-file load decision.
// Portable: the Windows worker measures, these tests decide.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "qcore/security/codec_pin.hpp"

namespace {

using qcore::security::codec_interface_facts;
using qcore::security::codec_load_state;
using qcore::security::codec_measurement;
using qcore::security::codec_pin_entry;
using qcore::security::codec_pin_sets;
using qcore::security::sha256_digest;

sha256_digest digest_of(std::uint8_t seed) {
  sha256_digest digest{};
  digest.fill(seed);
  return digest;
}

codec_pin_entry entry(std::string name, std::uint8_t seed) {
  return codec_pin_entry{std::move(name), digest_of(seed)};
}

std::vector<codec_pin_entry> pinned_set() {
  return {entry("avcodec-61.dll", 1), entry("avutil-59.dll", 2),
          entry("zlib1.dll", 3)};
}

}  // namespace

TEST(CodecPinDigest, MatchingSetIsAccepted) {
  const auto pinned = pinned_set();
  const auto measured = pinned_set();
  EXPECT_TRUE(
      qcore::security::verify_codec_pin_set(codec_pin_sets{pinned, measured})
          .has_value());
}

TEST(CodecPinDigest, MismatchedDigestIsRefusedAndNamesTheFile) {
  const auto pinned = pinned_set();
  auto measured = pinned_set();
  measured[0].digest = digest_of(9);
  const auto result =
      qcore::security::verify_codec_pin_set(codec_pin_sets{pinned, measured});
  ASSERT_FALSE(result.has_value());
  EXPECT_NE(result.error().message.find("avcodec-61.dll"), std::string::npos);
  EXPECT_NE(result.error().message.find("expected"), std::string::npos);
}

TEST(CodecPinDigest, MissingFileIsRefused) {
  const auto pinned = pinned_set();
  auto measured = pinned_set();
  measured.pop_back();
  const auto result =
      qcore::security::verify_codec_pin_set(codec_pin_sets{pinned, measured});
  ASSERT_FALSE(result.has_value());
  EXPECT_NE(result.error().message.find("missing"), std::string::npos);
  EXPECT_NE(result.error().message.find("zlib1.dll"), std::string::npos);
}

TEST(CodecPinDigest, FileThePinDoesNotNameIsRefused) {
  const auto pinned = pinned_set();
  auto measured = pinned_set();
  measured.push_back(entry("libx264-164.dll", 7));
  const auto result =
      qcore::security::verify_codec_pin_set(codec_pin_sets{pinned, measured});
  ASSERT_FALSE(result.has_value());
  EXPECT_NE(result.error().message.find("libx264-164.dll"), std::string::npos);
}

TEST(CodecReplacementDecision, PinnedBytesLoad) {
  const codec_interface_facts facts{};
  const auto decision = qcore::security::decide_codec_load(
      "avcodec-61.dll", codec_measurement{true, false}, facts);
  EXPECT_EQ(decision.state, codec_load_state::pinned);
  EXPECT_TRUE(decision.load);
  EXPECT_FALSE(decision.replacement);
  EXPECT_TRUE(decision.reason.empty());
}

TEST(CodecReplacementDecision, DifferingBytesWithoutOptInAreRefused) {
  const codec_interface_facts facts{};
  const auto decision = qcore::security::decide_codec_load(
      "avcodec-61.dll", codec_measurement{false, false}, facts);
  EXPECT_EQ(decision.state, codec_load_state::refused_mismatch);
  EXPECT_FALSE(decision.load);
  // The refusal has to name the opt-in file: a route nobody can find does not
  // satisfy LGPL 2.1 section 6(b) in practice.
  EXPECT_NE(decision.reason.find("REPLACEMENT.txt"), std::string::npos);
}

TEST(CodecReplacementDecision,
     DifferingBytesWithOptInAndPassingInterfaceAreAcceptedAndFlagged) {
  const codec_interface_facts facts{};
  const auto decision = qcore::security::decide_codec_load(
      "avcodec-61.dll", codec_measurement{false, true}, facts);
  EXPECT_EQ(decision.state, codec_load_state::replacement);
  EXPECT_TRUE(decision.load);
  EXPECT_TRUE(decision.replacement);
  EXPECT_FALSE(decision.reason.empty());
}

TEST(CodecReplacementDecision, FailingInterfaceCheckIsRefusedAndNamesTheCheck) {
  codec_interface_facts facts{};
  facts.version_matches = false;
  facts.detail = "libavcodec major 60, this build was made with major 61";
  const auto decision = qcore::security::decide_codec_load(
      "avcodec-61.dll", codec_measurement{false, true}, facts);
  EXPECT_EQ(decision.state, codec_load_state::refused_interface);
  EXPECT_FALSE(decision.load);
  EXPECT_NE(decision.reason.find("major 60"), std::string::npos);
  EXPECT_NE(decision.reason.find("REPLACEMENT.txt"), std::string::npos);
}
