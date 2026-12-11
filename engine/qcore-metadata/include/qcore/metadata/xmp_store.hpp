// qcore::metadata — Adobe XMP-class unified asset metadata packet (Stage A).
// Shared by AssetDraft, LightDraft, PhotoDraft, FilmCraft, AudioDraft, and
// PageDraft. Pure C++20; zero vendor dependencies.
#pragma once

#include <cstdint>
#include <utility>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::metadata {

namespace errors {
inline constexpr int kMetadataInvalidKey = 17001;
inline constexpr int kMetadataInvalidRating = 17002;
inline constexpr int kMetadataInvalidLabel = 17003;
inline constexpr int kMetadataInvalidJson = 17004;
}  // namespace errors

inline constexpr std::uint8_t kMaxRating = 5;

enum class color_label : std::uint8_t {
  none,
  red,
  yellow,
  green,
  blue,
  purple,
};

// Validates a namespaced XMP property key in `prefix:name` form using ASCII
// letters, digits, '-', and '_' (non-empty prefix and non-empty name).
[[nodiscard]] bool is_valid_xmp_key(std::string_view key) noexcept;

[[nodiscard]] std::string_view to_string(color_label label) noexcept;
[[nodiscard]] qcore::result<color_label> parse_color_label(
    std::string_view text);

class xmp_packet {
 public:
  [[nodiscard]] qcore::result<void> set_rating(std::uint8_t stars);
  [[nodiscard]] std::uint8_t rating() const noexcept { return rating_; }

  void set_label(color_label label) noexcept { label_ = label; }
  [[nodiscard]] color_label label() const noexcept { return label_; }

  [[nodiscard]] qcore::result<void> add_keyword(std::string keyword);
  bool remove_keyword(std::string_view keyword);
  [[nodiscard]] const std::vector<std::string>& keywords() const noexcept {
    return keywords_;
  }

  [[nodiscard]] qcore::result<void> set_property(std::string key,
                                                 std::string value);
  [[nodiscard]] std::optional<std::string> get_property(
      std::string_view key) const;
  bool remove_property(std::string_view key);
  using property_list = std::vector<std::pair<std::string, std::string>>;
[[nodiscard]] const property_list&
  properties() const noexcept {
    return properties_;
  }

  [[nodiscard]] std::string to_json() const;
  [[nodiscard]] static qcore::result<xmp_packet> from_json(
      const std::string& json_text);

 private:
  std::uint8_t rating_ = 0;
  color_label label_ = color_label::none;
  std::vector<std::string> keywords_;
  property_list properties_;
};

}  // namespace qcore::metadata
