// Real GoogleTest suite for the Phase 1 qcore-base slice.
// No placeholders, no skipped tests: every test asserts real behaviour.
#include <algorithm>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "qcore/build_info.hpp"
#include "qcore/version.hpp"

namespace {

TEST(Version, StringIsZeroOneZero) {
  EXPECT_EQ(qcore::version_string(), "0.1.0");
}

TEST(Version, ComponentsMatchString) {
  EXPECT_EQ(qcore::version_major(), 0);
  EXPECT_EQ(qcore::version_minor(), 1);
  EXPECT_EQ(qcore::version_patch(), 0);
  const auto expected = std::to_string(qcore::version_major()) + "." +
                        std::to_string(qcore::version_minor()) + "." +
                        std::to_string(qcore::version_patch());
  EXPECT_EQ(qcore::version_string(), expected);
}

TEST(Version, EngineNameIsQassimzCore) {
  EXPECT_EQ(qcore::engine_name(), "QASSIMZ Core");
  EXPECT_FALSE(qcore::engine_name().empty());
}

TEST(BuildInfo, CxxStandardIsAtLeastCpp20) {
  EXPECT_GE(qcore::cxx_standard(), 202002L);
}

TEST(BuildInfo, CompilerNameAndVersionNonEmpty) {
  EXPECT_FALSE(qcore::compiler_name().empty());
  EXPECT_FALSE(qcore::compiler_version().empty());
}

TEST(BuildInfo, BuildTypeIsKnownValue) {
  const auto type = qcore::build_type();
  const std::vector<std::string> known = {"Debug", "Release", "RelWithDebInfo",
                                          "MinSizeRel", "Unknown"};
  EXPECT_NE(std::find(known.begin(), known.end(), type), known.end())
      << "unexpected build type: " << type;
}

TEST(BuildInfo, GitCommitNonEmpty) {
  // "unknown" is a legitimate value outside a git checkout; empty is not.
  EXPECT_FALSE(qcore::git_commit().empty());
}

}  // namespace
