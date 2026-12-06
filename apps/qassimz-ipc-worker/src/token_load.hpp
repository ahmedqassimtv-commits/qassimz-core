// Session-token parsing for the worker entry point (F-19).
// Extracted from main.cpp so the wipe-on-failure behaviour is
// unit-testable on every platform: every exit path zeroizes the
// caller's token text and decoded bytes, including the
// wrong-length path that previously returned without wiping.
//
// DECLARATIONS ONLY. The definitions live in token_load.cpp on
// purpose. As inline bodies in this header, MSVC /analyze
// inlined the whole parse into each test case, pinned the
// wrong-length branch, and folded the wipe assertions into
// constant comparisons (C6326 at the EXPECT sites). /analyze is
// per-translation-unit, so a real object boundary keeps the
// parse opaque to the analyzer and the assertions about its
// behaviour.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/ipc/auth.hpp"
#include "qcore/result.hpp"

namespace qcore::worker {

// Strict hex decode (even length, hex characters only), local so
// this stays portable; mirrors qcore::ipc::detail::hex_decode's
// semantics. Wipes its own scratch buffer on failure.
qcore::result<std::vector<std::uint8_t>> decode_token_hex(
    std::string_view text);

// Parses token_text (64 hex chars) into out. token_text and
// token_bytes are wiped with secure_zero on every path --
// success, invalid hex, and wrong length alike -- so no copy of
// the token survives in the caller's buffers.
qcore::result<void> parse_session_token(
    std::string& token_text, std::vector<std::uint8_t>& token_bytes,
    qcore::ipc::session_token& out);

}  // namespace qcore::worker
