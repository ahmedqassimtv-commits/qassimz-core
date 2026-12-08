// apps/qassimz-host — portable payload validation and error reply helper
// for host.open_document (ORDER 57, section 4.2).
//
// Pure, portable, and bridge-independent so it builds and tests on both
// Windows and Linux.
#pragma once

#include <chrono>
#include <cstddef>

#include "qcore/json/json.hpp"

namespace qassimz::host_app {

inline constexpr std::size_t kMaxOpenDocumentPathBytes = 32767;
inline constexpr std::chrono::milliseconds kOpenDocumentWorkerTimeout{5000};

// Validates a bridge payload for host.open_document: must be a JSON object
// containing exactly one key "path" whose value is a non-empty string of at
// most kMaxOpenDocumentPathBytes bytes.
[[nodiscard]] bool validate_open_document_request(
    const qcore::json::value& payload);

// Builds the flat bridge reply when call_worker_sync returns err() or
// yields an unparseable reply:
// {"ok":false,"code":"worker_failed","message":"<error_code>"}.
[[nodiscard]] qcore::json::value make_worker_failed_reply(int error_code);

}  // namespace qassimz::host_app
