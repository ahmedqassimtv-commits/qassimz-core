// Internal seams for qcore::storage::database tests (never installed).
#pragma once

#include <cstddef>
#include <vector>

#include "io_backend.hpp"
#include "qcore/result.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/database.hpp"

namespace qcore::storage::detail {

// STO-13: validates that a byte/character length fits in a non-negative SQLite
// `int` parameter (<= INT_MAX).
qcore::result<int> checked_int_size(std::size_t size, const char* what);

// STO-15: runs database::migrate() using an explicit io_backend and
// atomic_write_options so tests can verify retry counts deterministically.
qcore::result<void> migrate_with_backend(
    database& db, const std::vector<migration>& migrations,
    io_backend& backend, const atomic_write_options& backup_options);

}  // namespace qcore::storage::detail
