// qcore::audio::channel_layout — the four channel layouts of v1 and the channel
// count each one means (audio Stage A).
//
// The channel order is fixed per layout and documented here, because a layout
// whose order is not written down is not a layout:
//   mono         C
//   stereo       L R
//   surround_5_1 L R C LFE Ls Rs
//   surround_7_1 L R C LFE Ls Rs Lrs Rrs
//
// Nothing in this module maps between layouts yet. A layout mismatch in a mix
// is refused (errors::kAudioLayoutMismatch) rather than up- or down-mixed,
// because a channel map is a decision about content and not about buffers.
#pragma once

#include <cstdint>

namespace qcore::audio {

enum class channel_layout : std::uint8_t {
  mono = 0,
  stereo = 1,
  surround_5_1 = 2,
  surround_7_1 = 3,
};

// The channels a layout carries: 1, 2, 6 or 8. Zero for a value that is not
// one of the four layouts, which is how every caller detects an unknown one.
[[nodiscard]] constexpr std::uint8_t channel_count(channel_layout layout) noexcept {
  switch (layout) {
    case channel_layout::mono:
      return 1U;
    case channel_layout::stereo:
      return 2U;
    case channel_layout::surround_5_1:
      return 6U;
    case channel_layout::surround_7_1:
      return 8U;
    default:
      return 0U;
  }
}

}  // namespace qcore::audio
