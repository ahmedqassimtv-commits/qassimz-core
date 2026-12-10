// qcore::text::line — the width and height sums, and the one constructor
// path that judges the metrics.
#include "qcore/text/line.hpp"

#include <limits>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/text/errors.hpp"

namespace qcore::text {

std::int64_t width_26_6(const line& value) {
  std::int64_t total = 0;
  for (const shaped_run& run : value.runs) {
    total += width_26_6(run);
  }
  return total;
}

std::int64_t height_26_6(const line& value) {
  return static_cast<std::int64_t>(value.ascent_26_6) + value.descent_26_6 +
         value.leading_26_6;
}

result<line> make_line(std::vector<shaped_run> runs, std::int32_t ascent_26_6,
                       std::int32_t descent_26_6, std::int32_t leading_26_6) {
  if (ascent_26_6 < 0 || descent_26_6 < 0 || leading_26_6 < 0) {
    return result<line>::err(make_error(
        qcore::errors::kInvalidArgument,
        "line metrics must not be negative", errors::kCategory));
  }
  const std::int64_t height = static_cast<std::int64_t>(ascent_26_6) +
                              descent_26_6 + leading_26_6;
  if (height > std::numeric_limits<std::int32_t>::max()) {
    return result<line>::err(make_error(
        errors::kTextMetricOverflow,
        "line ascent, descent and leading overflow the fixed-point range",
        errors::kCategory));
  }
  line value;
  value.runs = std::move(runs);
  value.ascent_26_6 = ascent_26_6;
  value.descent_26_6 = descent_26_6;
  value.leading_26_6 = leading_26_6;
  return result<line>::ok(std::move(value));
}

}  // namespace qcore::text
