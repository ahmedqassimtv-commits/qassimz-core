// qcore::plugin built-in adapters (ORDER 65 Stage F, item 5).
//
// The order requires the importers and effects qcore ships to register through
// the same registry as third-party ones, with a built-in flag. Both adapters
// below are ordinary v1 class tables whose function pointers point into this
// module, so the host code that drives a built-in and the host code that drives
// a plugin file are the same code.
#pragma once

#include "qcore/plugin/registry.hpp"
#include "qcore/result.hpp"

namespace qcore::plugin {

// The still-image importer qcore-image already provides, as a v1 importer:
// `probe` is qcore::image::identify_format over the same 64 KiB head, and
// `open` decodes those bytes. A format whose decode needs more than the head
// bytes is refused rather than half-read (see the note in builtins.cpp).
inline constexpr const char* kBuiltinImporterId = "qcore.image.still";

// One exposure control from qcore-color, as a v1 video effect: the parameter is
// stops, and the render path is qcore::color::evaluate_preset with a single
// exposure node.
inline constexpr const char* kBuiltinEffectId = "qcore.color.exposure";

// Registers both adapters in `registry`. Fails only if the registry already
// holds one of the two ids.
[[nodiscard]] result<void> register_builtins(plugin_registry& registry);

}  // namespace qcore::plugin
