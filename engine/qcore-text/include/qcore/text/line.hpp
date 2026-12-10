// qcore::text::line — one laid-out line as a value (ORDER 68 Stage A).
//
// A line is runs plus the vertical metrics they share. Breaking text into
// lines is a later stage (greedy breaking for v1, the owner's D4 decision);
// Stage A carries the type a breaker will produce, with the two sums every
// consumer needs computed in one place.
#pragma once

#include <cstdint>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/text/shaped_run.hpp"

namespace qcore::text {

struct line {
  std::vector<shaped_run> runs;
  // Vertical metrics in 26.6 fixed point, all non-negative by construction:
  // make_line() is the only way the sums below are trusted, and it refuses
  // a negative metric rather than letting a height come out negative.
  std::int32_t ascent_26_6 = 0;
  std::int32_t descent_26_6 = 0;
  std::int32_t leading_26_6 = 0;

  bool operator==(const line& other) const = default;
};

// The line's width: the sum of its runs' widths, computed wide.
std::int64_t width_26_6(const line& value);

// The line's height: ascent + descent + leading, computed wide. For a line
// built by make_line() the sum fits std::int32_t by construction.
std::int64_t height_26_6(const line& value);

// Build a line, judging the metrics first. A negative metric is a caller
// mistake and returns the common kInvalidArgument in the qcore.text
// category; a sum past the int32 range is kTextMetricOverflow.
result<line> make_line(std::vector<shaped_run> runs, std::int32_t ascent_26_6,
                       std::int32_t descent_26_6, std::int32_t leading_26_6);

}  // namespace qcore::text
