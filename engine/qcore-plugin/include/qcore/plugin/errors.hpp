// qcore::plugin error values (ORDER 65 item 5, Stage F).
//
// Category "qcore.plugin". The module owns the error-code block 10001-10099,
// the next free range after the host block (9001-9099) in the table in
// docs/ENGINE_API.md section 2, which is what ORDER 65 section 3.4 requires:
// "qcore-plugin takes the next free range in the table ... and adds its row in
// the same pull request". The row is added in that document by this change.
//
// The block is declared here and is not yet listed in the manifest inside
// .github/scripts/check_error_code_blocks.py, so that gate does not range-check
// these numbers. That manifest line is a CI-script edit and is outside this
// change's scope; until it lands, the block is checked by the range test in
// tests/test_plugin_loader.cpp instead.
#pragma once

#include "qcore/error.hpp"

namespace qcore::plugin::errors {

// The category string every qcore::plugin error carries.
inline constexpr const char* kCategory = "qcore.plugin";

// The file exports no qcore_plugin_metadata, so it is not a qcore plugin and
// its code is never entered (ORDER 65 section 3.3 step 2).
inline constexpr int kMissingMetadata = 10001;

// The metadata's struct_size is smaller than the v1 struct: the plugin was
// built against an older header than this host (section 3.3 step 3).
inline constexpr int kMetadataTooSmall = 10002;

// abi_major is not 1 (section 3.3 step 3).
inline constexpr int kAbiMajorMismatch = 10003;

// The metadata's id is null or empty, so nothing can name the plugin.
inline constexpr int kIdEmpty = 10004;

// Another plugin in this registry already holds that id.
inline constexpr int kIdDuplicate = 10005;

// The id belongs to a built-in. A file on disk may never override one
// (section 3.3 step 1).
inline constexpr int kIdCollidesWithBuiltin = 10006;

// The file could not be loaded as a module (missing, not a DLL, dependencies
// unresolved), or its bytes could not be read to hash them.
inline constexpr int kModuleLoadFailed = 10007;

// The class mask names a class whose entry point the file does not export
// (section 3.3 step 4).
inline constexpr int kMissingEntryPoint = 10008;

// The class mask names no class this host implements, so there is nothing to
// resolve.
inline constexpr int kNoV1Class = 10009;

// A class entry table is smaller than the v1 table: the same version handshake
// the metadata gets, applied to the table.
inline constexpr int kEntryTableTooSmall = 10010;

// The file is larger than the loader will read to hash and load it.
inline constexpr int kFileTooLarge = 10011;

// The plugin returned a negative code from probe, open, read_frame, describe or
// render. The message names the entry point and the code it returned.
inline constexpr int kPluginRefused = 10012;

// A frame descriptor handed to or returned from the plugin does not describe a
// readable buffer.
inline constexpr int kFrameRefused = 10013;

// The id asked for is not in the registry.
inline constexpr int kNotRegistered = 10014;

}  // namespace qcore::plugin::errors
