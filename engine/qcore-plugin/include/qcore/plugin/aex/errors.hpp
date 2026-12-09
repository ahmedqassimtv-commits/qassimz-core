// qcore::plugin::aex — error codes for the After Effects effect adapter.
//
// Block 10001-10099, category "qcore.plugin" (docs/ENGINE_API.md section 2).
// One code per distinct failure so a support log says which structure the
// loader refused, the same rule the image module applies to ICC profiles.
#pragma once

namespace qcore::plugin::aex::errors {

// The file could not be read at all (missing, unreadable, or a directory).
inline constexpr int kPluginFileUnreadable = 10001;
// The bytes are not a PE image: no MZ signature or no PE signature.
inline constexpr int kPluginNotPeImage = 10002;
// A structure the loader needs runs past the end of the file.
inline constexpr int kPluginImageTruncated = 10003;
// The optional header is neither PE32 nor PE32+, or a table is absurdly large.
inline constexpr int kPluginImageUnsupported = 10004;
// The export directory, or a name/ordinal it points at, is outside the image.
inline constexpr int kPluginExportTableUnreadable = 10005;
// The resource directory, or an entry in it, is outside the image.
inline constexpr int kPluginResourceTableUnreadable = 10006;
// A PiPL resource exists but its property list does not parse.
inline constexpr int kPluginPiplMalformed = 10007;

}  // namespace qcore::plugin::aex::errors
