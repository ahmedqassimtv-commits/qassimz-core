// FontDraft — the activation payload (ORDER 66, Stage C).
//
// Serving the faces and the second virtual host are one mechanism: the page
// can only render a face it can fetch, and the only thing that can serve
// bytes to the page without an HTTP client is WebView2's own host-to-folder
// mapping. `qcore::fonts::font_store` materialises a verified face at
// `<store>/served/files/<aa>/<sha256>.<ext>` and the host maps
// `<store>/served` as a virtual host, so the page fetches exactly the path
// the index names. No HTTP transport exists in the engine.
//
// This module is the pure half: given the snapshot, the family, the base URL
// of the mapped host and the served path of each face the caller
// materialised, it builds the bridge payload the panel turns into @font-face
// rules. Lists follow the numbered-key convention (docs/ENGINE_API.md).
//
// A deprecated face is never activated: it is reported under `skipped` with
// its reason, so the panel can say why the face it shows cannot be used.
#pragma once

#include <map>
#include <string>
#include <string_view>

#include "qcore/fonts/index.hpp"
#include "qcore/result.hpp"

namespace qassimz::fontdraft {

inline constexpr std::string_view kActivateRequestType = "fonts.activate";
inline constexpr std::string_view kReleaseRequestType = "fonts.release";

// font_id -> path relative to the served root, exactly as the index names it
// (`files/<aa>/<sha256>.<ext>`).
using served_paths = std::map<std::string, std::string>;

// The origin of the mapped asset host, with no trailing slash
// (`https://fonts.qassimz.local`). A named type rather than a second bare
// std::string_view: the family id and the origin are both string_views and
// must not be interchangeable at a call site.
struct asset_origin {
  std::string_view value;
};

// One family's faces as a bridge payload object:
//   {"family": "...", "name": "...", "face_count": N, "skipped_count": M,
//    "faces":   {"0": {"weight": 400, "style": "regular", "format": "ttf",
//                      "sha256": "...", "font_id": "...",
//                      "url": "https://<host>/files/aa/<sha256>.ttf"}},
//    "skipped": {"0": {"font_id": "...", "weight": 400, "reason": "deprecated"}}}
// `origin` is the origin of the mapped host with no trailing slash
// (`https://fonts.qassimz.local`).
// Refuses with kInvalidArgument when the family is not in the index.
[[nodiscard]] qcore::result<std::string> faces_payload(
    const qcore::fonts::index_snapshot& snapshot, std::string_view family_id,
    asset_origin origin, const served_paths& served);

}  // namespace qassimz::fontdraft
