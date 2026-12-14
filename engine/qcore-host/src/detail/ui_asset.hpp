#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace qcore::host::detail {

// Percent-decodes one URL path and normalises it into a path relative to the
// UI root. Returns nullopt for anything that must be refused rather than
// repaired: an empty path, an absolute or drive-qualified path, a UNC form, a
// backslash, a control character, an invalid percent escape, or any "." or
// ".." component after decoding. Refusing by default is the whole point: a
// handler that serves files to a WebView is only a small surface when it never
// resolves outside its root.
[[nodiscard]] std::optional<std::string> normalize_ui_asset_path(
    std::string_view url_path);

// The media type for a normalised path, from a fixed table. An unknown
// extension is application/octet-stream, and the caller must then mark the
// response as an attachment rather than guess a type.
[[nodiscard]] std::string_view ui_asset_mime_type(std::string_view relative_path);

// True when the extension is not in the table, so the response is a download.
[[nodiscard]] bool ui_asset_is_opaque(std::string_view relative_path);

}  // namespace qcore::host::detail
