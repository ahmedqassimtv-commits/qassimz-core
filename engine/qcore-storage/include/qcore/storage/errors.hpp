// qcore::storage::errors — storage module error codes (Phase 05, block
// 3000-3099). Pure C++20 public header: no platform or vendor headers.
#pragma once

namespace qcore::storage::errors {

inline constexpr int kStorageIoFailed = 3000;
inline constexpr int kStorageDiskFull = 3001;
inline constexpr int kStorageSharingViolation = 3002;
inline constexpr int kStorageAlreadyRunning = 3003;
inline constexpr int kStorageJournalCorrupt = 3004;
inline constexpr int kStorageSettingsInvalid = 3005;
inline constexpr int kStorageSchemaTooNew = 3006;
inline constexpr int kStorageNotFound = 3007;
inline constexpr int kStorageCorrupt = 3008;
inline constexpr int kStorageAccessDenied = 3009;
inline constexpr int kStorageDatabaseError = 3010;
inline constexpr int kStorageMigrationFailed = 3011;
inline constexpr int kStorageBackupFailed = 3012;
inline constexpr int kStorageCorruptionDetected = 3013;

}  // namespace qcore::storage::errors
