// apps/qassimz-ipc-worker — session token hex parsing with guaranteed
// zeroization on every exit path (F-19).
#pragma once

#include <cstddef>
#include <string>

#include "qcore/ipc/auth.hpp"
#include "qcore/result.hpp"

namespace qassimz::worker {

// Decodes a 64-hex-character session token into a fixed-size session_token.
// Wipes `token_text` in place (via qcore::security::secure_zero) on EVERY
// path — success, wrong length, or invalid hex — and wipes any partial
// decoded bytes before returning an error.
qcore::result<qcore::ipc::session_token> parse_session_token_hex(
    std::string& token_text);

// Returns true iff every byte in [data, data + size) is zero.
// Defined out-of-line in token_load.cpp so callers' translation units do not
// see the loop body during static analysis.
bool is_buffer_all_zero(const void* data, std::size_t size) noexcept;

}  // namespace qassimz::worker
