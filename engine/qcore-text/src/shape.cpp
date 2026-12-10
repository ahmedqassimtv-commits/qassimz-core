// qcore::text::shape — the Stage A shaping contract, and the UTF-8
// well-formedness check that guards it. Stage B replaces the refusal at the
// end of shape() with the real engine; the checks above it stay.
#include "qcore/text/shaped_run.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/text/errors.hpp"

namespace qcore::text {
namespace {

// Well-formed UTF-8, checked code point by code point: continuation bytes
// where they belong, no overlong forms, no surrogate halves, nothing past
// U+10FFFF. Written out rather than borrowed because Stage A has no Unicode
// dependency (the owner's D3 decision: no ICU, bidi in-house from the
// Unicode algorithm in a later stage).
bool is_well_formed_utf8(std::string_view text) {
  std::size_t index = 0;
  while (index < text.size()) {
    const auto first = static_cast<std::uint8_t>(text[index]);
    if (first < 0x80U) {
      ++index;
      continue;
    }
    std::size_t length = 0;
    std::uint32_t code_point = 0;
    std::uint32_t minimum = 0;
    if (first >= 0xC2U && first <= 0xDFU) {
      length = 2;
      code_point = static_cast<std::uint32_t>(first & 0x1FU);
      minimum = 0x80U;
    } else if (first >= 0xE0U && first <= 0xEFU) {
      length = 3;
      code_point = static_cast<std::uint32_t>(first & 0x0FU);
      minimum = 0x800U;
    } else if (first >= 0xF0U && first <= 0xF4U) {
      length = 4;
      code_point = static_cast<std::uint32_t>(first & 0x07U);
      minimum = 0x10000U;
    } else {
      // 0x80-0xC1 (continuation byte or an overlong two-byte lead) and
      // 0xF5-0xFF never start a code point.
      return false;
    }
    if (index + length > text.size()) {
      return false;
    }
    for (std::size_t offset = 1; offset < length; ++offset) {
      const auto next = static_cast<std::uint8_t>(text[index + offset]);
      if ((next & 0xC0U) != 0x80U) {
        return false;
      }
      code_point = (code_point << 6U) | (next & 0x3FU);
    }
    if (code_point < minimum || code_point > 0x10FFFFU ||
        (code_point >= 0xD800U && code_point <= 0xDFFFU)) {
      return false;
    }
    index += length;
  }
  return true;
}

}  // namespace

std::int64_t width_26_6(const shaped_run& run) {
  std::int64_t total = 0;
  for (const glyph& entry : run.glyphs) {
    total += entry.x_advance_26_6;
  }
  return total;
}

result<shaped_run> shape(std::string_view text, const style& run_style) {
  const result<void> style_check = validate_style(run_style);
  if (!style_check.has_value()) {
    return result<shaped_run>::err(style_check.error());
  }
  shaped_run run;
  run.run_direction = run_style.run_direction;
  run.run_style = run_style;
  if (text.empty()) {
    return result<shaped_run>::ok(std::move(run));
  }
  if (!is_well_formed_utf8(text)) {
    return result<shaped_run>::err(make_error(
        errors::kTextInvalidUtf8, "text input is not well-formed UTF-8",
        errors::kCategory));
  }
  return result<shaped_run>::err(make_error(
      errors::kTextShapingUnavailable,
      "text shaping arrives in Stage B; Stage A carries the types and the "
      "empty-input contract only",
      errors::kCategory));
}

}  // namespace qcore::text
