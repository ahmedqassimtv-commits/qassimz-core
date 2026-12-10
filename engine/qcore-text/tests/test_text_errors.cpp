// qcore-text error-block tests (ORDER 68 Stage A).
//
// The block is 13001-13099 because 11001-11099 belongs to qcore-fonts and
// 12001-12099 to qcore-audio. These cases read the codes through a runtime
// list so the checks compare values the test observed, not constants the
// compiler can fold away; the CI gate in check_error_code_blocks.py holds
// the same partition from the manifest side.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "qcore/text/errors.hpp"

namespace {

std::vector<int> all_codes() {
  return {qcore::text::errors::kTextInvalidStyle,
          qcore::text::errors::kTextInvalidUtf8,
          qcore::text::errors::kTextUnsupportedScript,
          qcore::text::errors::kTextUnsupportedFeature,
          qcore::text::errors::kTextShapingUnavailable,
          qcore::text::errors::kTextShapingFailed,
          qcore::text::errors::kTextMetricOverflow,
          qcore::text::errors::kTextInternal};
}

}  // namespace

TEST(TextErrors, EveryCodeIsInsideTheBlock) {
  for (const int code : all_codes()) {
    EXPECT_GE(code, 13001);
    EXPECT_LE(code, 13099);
  }
}

TEST(TextErrors, EveryCodeIsDistinct) {
  std::vector<int> codes = all_codes();
  std::sort(codes.begin(), codes.end());
  const auto unique_end = std::unique(codes.begin(), codes.end());
  EXPECT_EQ(static_cast<std::size_t>(unique_end - codes.begin()), codes.size());
}

TEST(TextErrors, CategoryNamesTheModule) {
  EXPECT_EQ(std::string(qcore::text::errors::kCategory), "qcore.text");
}
