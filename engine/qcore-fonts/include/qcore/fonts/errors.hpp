// qcore::fonts::errors — font library module error codes (ORDER 66, block
// 11001-11099, category "qcore.fonts"). Pure C++20 public header: no
// platform or vendor headers. A code is allocated once and never
// renumbered; match on category and code together.
#pragma once

namespace qcore::fonts::errors {

// The category string every qcore::fonts error carries.
inline constexpr const char* kCategory = "qcore.fonts";

// Index state, as ORDER 66 section 2.4 names it. The first nine are the
// order's own list and keep its numbers.
inline constexpr int kFontsIndexStale = 11001;         // cached index in force, source unreachable
inline constexpr int kFontsIndexUnreachable = 11002;   // no index and no cache
inline constexpr int kFontsSchemaUnsupported = 11003;  // index schema is newer than this build
inline constexpr int kFontsIndexInvalid = 11004;       // field missing, wrong type, or self-inconsistent
inline constexpr int kFontsFileMissing = 11005;        // font file absent at the source
inline constexpr int kFontsHashMismatch = 11006;       // bytes do not match the index hash
inline constexpr int kFontsFaceMismatch = 11007;       // name/OS-2 tables disagree with the index
inline constexpr int kFontsCacheCorrupt = 11008;       // cached file unreadable, refetch once
inline constexpr int kFontsLicenceMissing = 11009;     // family licence file absent

// Module-internal failures that have no row in the order's table. They
// never reach the UI as a library state; they explain why an operation
// could not start.
inline constexpr int kFontsIndexUnreadable = 11010;  // index bytes could not be read at all
inline constexpr int kFontsSourceRejected = 11011;   // source refused the relative path (escape, absolute)
inline constexpr int kFontsSourceFailed = 11012;     // source I/O failed for another reason
inline constexpr int kFontsDuplicateId = 11013;      // two entries claim one font id
inline constexpr int kFontsCursorInvalid = 11014;    // paging cursor does not name a known family

}  // namespace qcore::fonts::errors
