// qcore::security::codec_pin — the codec pin policy (REG-267).
#include "qcore/security/codec_pin.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace qcore::security {
namespace {

std::string lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  });
  return out;
}

const codec_pin_entry* find_entry(std::span<const codec_pin_entry> entries,
                                  const std::string& lowered) {
  for (const auto& entry : entries) {
    if (lower(entry.name) == lowered) {
      return &entry;
    }
  }
  return nullptr;
}

}  // namespace

std::string codec_digest_hex(const sha256_digest& digest) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(digest.size() * 2U);
  for (const std::uint8_t byte : digest) {
    out.push_back(kHex[byte >> 4U]);
    out.push_back(kHex[byte & 0x0FU]);
  }
  return out;
}

qcore::result<void> verify_codec_pin_set(const codec_pin_sets& sets) {
  const std::span<const codec_pin_entry> pinned = sets.pinned;
  const std::span<const codec_pin_entry> measured = sets.measured;
  if (pinned.empty()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kUnsupported,
        "codec pin is empty: this build cannot verify its codec runtime",
        "worker-codecs"));
  }
  for (std::size_t i = 0; i < pinned.size(); ++i) {
    const std::string name = lower(pinned[i].name);
    if (name.empty()) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kInvalidArgument, "codec pin entry has no file name",
          "worker-codecs"));
    }
    for (std::size_t j = i + 1U; j < pinned.size(); ++j) {
      if (lower(pinned[j].name) == name) {
        return qcore::result<void>::err(qcore::make_error(
            qcore::errors::kInvalidArgument,
            "codec pin names " + name + " more than once", "worker-codecs"));
      }
    }
    const codec_pin_entry* actual = find_entry(measured, name);
    if (actual == nullptr) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kIoError,
          "packaged codec file is missing: " + name + " (the pin expects it)",
          "worker-codecs"));
    }
    if (!constant_time_equal(actual->digest, pinned[i].digest)) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kUnsupported,
          "packaged codec file is not the build this version pins: " + name +
              " (expected " + codec_digest_hex(pinned[i].digest) + ", found " +
              codec_digest_hex(actual->digest) + ")",
          "worker-codecs"));
    }
  }
  for (const auto& entry : measured) {
    const std::string name = lower(entry.name);
    if (find_entry(pinned, name) == nullptr) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kUnsupported,
          "packaged codec directory holds a file this build does not pin: " +
              name,
          "worker-codecs"));
    }
  }
  return qcore::result<void>::ok();
}

codec_load_decision decide_codec_load(std::string_view name,
                                      const codec_measurement& measurement,
                                      const codec_interface_facts& facts) {
  codec_load_decision decision{};
  const std::string file(name);
  if (measurement.digest_matches) {
    decision.state = codec_load_state::pinned;
    decision.load = true;
    return decision;
  }
  if (!measurement.replacement_opt_in) {
    decision.state = codec_load_state::refused_mismatch;
    decision.reason =
        file +
        " is not the codec file this build pins (its SHA-256 differs from the "
        "pin), so nothing was loaded. If you installed a replacement build of "
        "the FFmpeg libraries, write worker-codecs\\" +
        std::string(kCodecReplacementOptInFile) +
        " naming that build and where it came from, then start the app again. "
        "Without that file a replacement is refused.";
    return decision;
  }
  if (!facts.version_matches || !facts.licence_is_lgpl ||
      !facts.exports_resolve) {
    decision.state = codec_load_state::refused_interface;
    decision.reason =
        file +
        " was replaced and the replacement is not interface-compatible with "
        "this build: " +
        (facts.detail.empty() ? std::string("the interface check failed")
                              : facts.detail) +
        ". Nothing was loaded. The pinned libraries and a compatible "
        "replacement both work; see worker-codecs\\" +
        std::string(kCodecReplacementOptInFile) + " and docs/CODEC-REPLACEMENT.md.";
    return decision;
  }
  decision.state = codec_load_state::replacement;
  decision.load = true;
  decision.replacement = true;
  decision.reason = file +
                    " differs from the build pin and was accepted as a user "
                    "replacement (interface check passed)";
  return decision;
}

}  // namespace qcore::security
