// qcore::text::validate_style — the one place a style is judged.
#include "qcore/text/style.hpp"

#include "qcore/error.hpp"
#include "qcore/text/errors.hpp"

namespace qcore::text {

result<void> validate_style(const style& value) {
  if (value.size_26_6 <= 0 || value.size_26_6 > kMaxSize26_6) {
    return result<void>::err(make_error(
        errors::kTextInvalidStyle,
        "text style size is outside 1..1024 points in 26.6 fixed point",
        errors::kCategory));
  }
  if (value.weight < kMinWeight || value.weight > kMaxWeight) {
    return result<void>::err(make_error(errors::kTextInvalidStyle,
                                        "text style weight is outside 100-900",
                                        errors::kCategory));
  }
  if (value.font_family.empty()) {
    return result<void>::err(make_error(errors::kTextInvalidStyle,
                                        "text style names no font family",
                                        errors::kCategory));
  }
  if (value.language.empty()) {
    return result<void>::err(make_error(errors::kTextInvalidStyle,
                                        "text style names no language",
                                        errors::kCategory));
  }
  return result<void>::ok();
}

}  // namespace qcore::text
