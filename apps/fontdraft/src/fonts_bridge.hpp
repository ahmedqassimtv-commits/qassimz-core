// FontDraft — bridge payloads for the font library (ORDER 66, Stage B).
//
// The bridge protocol (qcore::host::bridge, protocol v1) carries objects,
// strings, numbers, booleans and null only: a JSON array is refused by the
// strict parser and the whole library does not fit in the 64 KiB message
// limit. Lists therefore travel as objects keyed "0", "1", ... in order,
// with an explicit count beside them. A reader walks
// keys 0..count-1; the numeric keys are an ordered map, not an array.
//
// Pure and portable: no Win32, no WebView2, no IPC. The host calls these to
// answer fonts.families and fonts.status, and the tests exercise them on
// every platform the test suites run on.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "qcore/fonts/index.hpp"
#include "qcore/result.hpp"

namespace qassimz::fontdraft {

// Bridge request types this module answers (protocol v1 `type` field).
inline constexpr std::string_view kFamiliesRequestType = "fonts.families";
inline constexpr std::string_view kStatusRequestType = "fonts.status";

// One page of families as a bridge payload object:
//   {"library": "...", "library_version": "...", "cursor": "<request cursor>",
//    "family_count": N, "next_cursor": "...", "has_more": true|false,
//    "families": {"0": {"id": "...", "name": "...", "name_ar": "...",
//                       "designer": "...", "languages": "...",
//                       "licence": {"spdx","name","url","file","file_sha256"},
//                       "weight_count": N,
//                       "weights": {"0": {"weight": 400, "font_id": "...",
//                                        "style": "...", "format": "ttf",
//                                        "deprecated": false,
//                                        "usable": true}}}}}
// `cursor` is the cursor the caller asked for ("" for the first page) so a
// panel can tell a stale reply from a fresh one.
//
// A weight the family advertises stays in the list even when its font is
// deprecated: `deprecated` marks it and `usable` is false, because a face
// that silently disappears makes a designer distrust the whole panel. The
// panel SHOWS a deprecated weight and REFUSES to activate it - shown and
// refused, never shown and offered.
// Refuses with kFontsCursorInvalid for an unknown cursor, exactly as
// qcore::fonts::page_families does.
[[nodiscard]] qcore::result<std::string> families_payload(
    const qcore::fonts::index_snapshot& snapshot, std::string_view cursor,
    std::size_t limit);

// The library summary and the excluded list as a bridge payload object:
//   {"library","library_version","generated_at","notice",
//    "family_count": N, "font_count": N, "excluded_count": N,
//    "excluded": {"0": {"id","name","reason","evidence"}}}
// The excluded list is small and never paged (ORDER 66 section 2.2: the
// panel shows why a family is absent).
[[nodiscard]] qcore::result<std::string> status_payload(
    const qcore::fonts::index_snapshot& snapshot);

}  // namespace qassimz::fontdraft
