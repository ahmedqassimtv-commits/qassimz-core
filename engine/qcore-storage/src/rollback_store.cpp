// qcore::storage::persistent_rollback_guard implementation (Phase 05 PR 4,
// hardened in Commit 5a: SEC-05, SEC-06, SEC-12, SEC-13, SEC-14, SEC-15).
#include "qcore/storage/rollback_store.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "io_backend.hpp"
#include "store_file_lock.hpp"
#include "qcore/json/json.hpp"
#include "qcore/resource.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/security/secret_buffer.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"
#include "rollback_store_internal.hpp"

namespace qcore::storage {
namespace {

constexpr const char* kCategory = "storage.rollback_store";
// JSON numbers are doubles in qcore-json; counters beyond 2^53 - 1 cannot be
// represented exactly and are rejected instead of silently rounded.
constexpr double kMaxExactJsonInteger = 9007199254740991.0;  // 2^53 - 1
constexpr std::int64_t kMaxExactJsonInt64 = 9007199254740991LL;

std::mutex& hooks_mutex() {
  static std::mutex m;
  return m;
}

detail::rollback_store_hooks& hooks_storage() {
  static detail::rollback_store_hooks h{};
  return h;
}

void wipe_memory(void* ptr, std::size_t size) noexcept {
  if (ptr == nullptr || size == 0U) {
    return;
  }
  const detail::rollback_store_hooks hooks = detail::get_rollback_store_hooks();
  if (hooks.zero_fn != nullptr) {
    hooks.zero_fn(ptr, size);
    return;
  }
  qcore::security::secure_zero(ptr, size);
}

qcore::result<std::vector<std::uint8_t>> protect_bytes(
    std::span<const std::uint8_t> plaintext) {
  const detail::rollback_store_hooks hooks = detail::get_rollback_store_hooks();
  if (hooks.protect_fn != nullptr) {
    return hooks.protect_fn(plaintext);
  }
  return qcore::security::dpapi_protect(plaintext);
}

qcore::result<qcore::security::secret_buffer> unprotect_bytes(
    std::span<const std::uint8_t> envelope) {
  const detail::rollback_store_hooks hooks = detail::get_rollback_store_hooks();
  if (hooks.unprotect_fn != nullptr) {
    return hooks.unprotect_fn(envelope);
  }
  return qcore::security::dpapi_unprotect(envelope);
}

qcore::error corrupt(std::string message) {
  return qcore::make_error(errors::kStorageCorrupt, std::move(message),
                           kCategory);
}

qcore::error io_failed(std::string message) {
  return qcore::make_error(errors::kStorageIoFailed, std::move(message),
                           kCategory);
}

bool valid_payload_type_id(std::string_view payload_type) {
  if (payload_type.empty() || payload_type.size() > 64U) {
    return false;
  }
  for (const char c : payload_type) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

qcore::result<std::uint64_t> json_counter(const qcore::json::value& value,
                                          const char* what) {
  if (!value.is_number()) {
    return qcore::result<std::uint64_t>::err(
        corrupt(std::string(what) + " is not a number"));
  }
  const double number = value.as_number();
  if (number < 0.0 || number > kMaxExactJsonInteger ||
      std::floor(number) != number) {
    return qcore::result<std::uint64_t>::err(
        corrupt(std::string(what) + " is not a valid counter"));
  }
  return qcore::result<std::uint64_t>::ok(static_cast<std::uint64_t>(number));
}

// Validates that `path` is either truly absent (returns std::nullopt) or a
// readable, non-reparse regular file <= kMaxRollbackStoreBytes (returns its
// raw bytes). Any OS error on the parent or path (ENOTDIR, EACCES, etc.) fails
// closed with kStorageIoFailed (SEC-12). Reparse points / symlinks and
// oversized files are rejected before reading (SEC-13).
struct read_store_result {
  bool exists = false;
  std::vector<std::uint8_t> bytes;
};

qcore::result<read_store_result> read_store_file_bounded_no_reparse(
    const std::filesystem::path& path) {
  if (path.has_parent_path() && !path.parent_path().empty()) {
    std::error_code parent_ec;
    const std::filesystem::file_status parent_status =
        std::filesystem::symlink_status(path.parent_path(), parent_ec);
    if (parent_ec) {
      if (parent_ec != std::errc::no_such_file_or_directory) {
        return qcore::result<read_store_result>::err(
            io_failed("cannot stat rollback store parent directory: " +
                      parent_ec.message()));
      }
    } else if (std::filesystem::exists(parent_status) &&
               !std::filesystem::is_directory(parent_status)) {
      return qcore::result<read_store_result>::err(
          io_failed("rollback store parent path is not a directory"));
    }
  }

  std::error_code ec;
  const std::filesystem::file_status status =
      std::filesystem::symlink_status(path, ec);
  if (ec) {
    if (ec == std::errc::no_such_file_or_directory) {
      return qcore::result<read_store_result>::ok(read_store_result{});
    }
    return qcore::result<read_store_result>::err(
        io_failed("cannot stat rollback store file: " + ec.message()));
  }
  if (!std::filesystem::exists(status)) {
    return qcore::result<read_store_result>::ok(read_store_result{});
  }
  if (std::filesystem::is_symlink(status)) {
    return qcore::result<read_store_result>::err(
        qcore::make_error(
            qcore::security::errors::kSecurityReparsePointRejected,
            "rollback store path is a symlink or reparse point", kCategory));
  }

#if defined(_WIN32)
  qcore::security::open_file_options open_opts;
  open_opts.access = qcore::security::file_access::read;
  open_opts.share = qcore::security::file_share::read;
  auto opened = qcore::security::open_file_no_reparse(path, open_opts);
  if (!opened.has_value()) {
    if (opened.error().code == qcore::errors::kNotFound) {
      return qcore::result<read_store_result>::ok(read_store_result{});
    }
    if (opened.error().code ==
        qcore::security::errors::kSecurityReparsePointRejected) {
      return qcore::result<read_store_result>::err(
          opened.error());
    }
    return qcore::result<read_store_result>::err(
        io_failed("cannot open rollback store file: " +
                  opened.error().message));
  }
  const qcore::security::unique_file_handle handle =
      std::move(opened).take_value();
  const HANDLE raw = static_cast<HANDLE>(handle.native_handle());
  LARGE_INTEGER file_size{};
  if (::GetFileSizeEx(raw, &file_size) == 0) {
    return qcore::result<read_store_result>::err(
        io_failed("cannot query rollback store file size"));
  }
  if (file_size.QuadPart < 0 ||
      static_cast<std::uint64_t>(file_size.QuadPart) > kMaxRollbackStoreBytes) {
    return qcore::result<read_store_result>::err(
        io_failed("rollback store file exceeds maximum allowed size"));
  }
  std::vector<std::uint8_t> envelope;
  envelope.reserve(static_cast<std::size_t>(file_size.QuadPart));
  std::vector<std::uint8_t> chunk(16384);  // heap: 16 KiB on the stack trips C6262 under /analyze
  while (true) {
    DWORD bytes_read = 0;
    if (::ReadFile(raw, chunk.data(), static_cast<DWORD>(chunk.size()),
                   &bytes_read, nullptr) == 0) {
      return qcore::result<read_store_result>::err(
          io_failed("rollback store read failed"));
    }
    if (bytes_read == 0U) {
      break;
    }
    if (envelope.size() + static_cast<std::size_t>(bytes_read) >
        kMaxRollbackStoreBytes) {
      return qcore::result<read_store_result>::err(
          io_failed("rollback store file exceeds maximum allowed size"));
    }
    envelope.insert(envelope.end(), chunk.data(),
                    chunk.data() + static_cast<std::size_t>(bytes_read));
  }
  return qcore::result<read_store_result>::ok(read_store_result{true, std::move(envelope)});
#else
  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW);
  if (fd < 0) {
    const int err = errno;
    if (err == ENOENT) {
      return qcore::result<read_store_result>::ok(read_store_result{});
    }
    if (err == ELOOP) {
      return qcore::result<read_store_result>::err(
          qcore::make_error(
              qcore::security::errors::kSecurityReparsePointRejected,
              "rollback store path is a symlink or reparse point", kCategory));
    }
    return qcore::result<read_store_result>::err(
        io_failed(std::string("cannot open rollback store file: ") +
                  std::strerror(err)));
  }
  const qcore::scope_exit close_fd([fd]() noexcept { (void)::close(fd); });

  struct stat sb {};
  if (::fstat(fd, &sb) != 0) {
    return qcore::result<read_store_result>::err(
        io_failed(std::string("cannot stat rollback store fd: ") +
                  std::strerror(errno)));
  }
  if (!S_ISREG(sb.st_mode)) {
    return qcore::result<read_store_result>::err(
        io_failed("rollback store path is not a regular file"));
  }
  if (sb.st_size < 0 ||
      static_cast<std::uint64_t>(sb.st_size) > kMaxRollbackStoreBytes) {
    return qcore::result<read_store_result>::err(
        io_failed("rollback store file exceeds maximum allowed size"));
  }

  std::vector<std::uint8_t> envelope;
  envelope.reserve(static_cast<std::size_t>(sb.st_size));
  std::vector<std::uint8_t> chunk(16384);  // heap: 16 KiB on the stack trips C6262 under /analyze
  while (true) {
    const ssize_t n = ::read(fd, chunk.data(), chunk.size());  // NOLINT(clang-analyzer-unix.BlockInCriticalSection) -- fd is a verified regular file (S_ISREG + size bound above): bounded local-disk IO, not a peer-blocking read; mutex_ must stay held across reload+merge to keep the update atomic (F-09)
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return qcore::result<read_store_result>::err(
          io_failed(std::string("rollback store read failed: ") +
                    std::strerror(errno)));
    }
    if (n == 0) {
      break;
    }
    const auto count = static_cast<std::size_t>(n);
    if (envelope.size() + count > kMaxRollbackStoreBytes) {
      return qcore::result<read_store_result>::err(
          io_failed("rollback store file exceeds maximum allowed size"));
    }
    envelope.insert(envelope.end(), chunk.data(), chunk.data() + count);
  }
  return qcore::result<read_store_result>::ok(read_store_result{true, std::move(envelope)});
#endif
}

// std::map/std::allocator move is nonthrowing by the standard; MSVC STL
// internals trigger a bugprone-exception-escape false positive here.
struct parsed_store_state {  // NOLINT(bugprone-exception-escape)
  std::map<std::string, std::uint64_t, std::less<>> versions;
  std::int64_t last_revocation_check = 0;
};

qcore::result<parsed_store_state> decode_store_envelope(
    std::span<const std::uint8_t> envelope) {
  auto plaintext = unprotect_bytes(envelope);
  if (!plaintext.has_value()) {
    // Fail-closed: a store that cannot be decrypted is never reinitialized.
    // D-20: preserve the DPAPI classification. A store written by
    // a different Windows user, a roaming-profile copy, or a
    // reset master key is an access problem (kSecurityAccessDenied
    // / kSecurityEnvelopeInvalid), not corruption — reporting it
    // as corrupt sends the user down the destructive recovery
    // path. Only a genuine DPAPI failure maps to corrupt.
    const qcore::error& unprotect_error = plaintext.error();
    if (unprotect_error.code ==
            qcore::security::errors::kSecurityAccessDenied ||
        unprotect_error.code ==
            qcore::security::errors::kSecurityEnvelopeInvalid) {
      return qcore::result<parsed_store_state>::err(unprotect_error);
    }
    return qcore::result<parsed_store_state>::err(
        corrupt("rollback store decryption failed: " +
                unprotect_error.message));
  }
  const std::span<const std::uint8_t> bytes = plaintext.value().bytes();
  std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  // SEC-14: wipe the decrypted JSON buffer on both success and failure paths.
  const qcore::scope_exit wipe_text(
      [&text]() noexcept { wipe_memory(text.data(), text.size()); });

  auto parsed = qcore::json::parse(text);
  if (!parsed.has_value()) {
    return qcore::result<parsed_store_state>::err(
        corrupt("rollback store JSON invalid: " + parsed.error().message));
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return qcore::result<parsed_store_state>::err(
        corrupt("rollback store root is not an object"));
  }
  for (const auto& [key, member] : root.as_object()) {
    (void)member;
    if (key != "versions" && key != "last_revocation_check") {
      return qcore::result<parsed_store_state>::err(
          corrupt("rollback store has unknown key: " + key));
    }
  }
  const qcore::json::value* versions = root.find("versions");
  const qcore::json::value* revocation = root.find("last_revocation_check");
  if (versions == nullptr || revocation == nullptr) {
    return qcore::result<parsed_store_state>::err(
        corrupt("rollback store is missing required keys"));
  }
  if (!versions->is_object()) {
    return qcore::result<parsed_store_state>::err(
        corrupt("rollback store versions is not an object"));
  }
  parsed_store_state state;
  for (const auto& [type_id, counter] : versions->as_object()) {
    if (!valid_payload_type_id(type_id)) {
      return qcore::result<parsed_store_state>::err(
          corrupt("rollback store has invalid payload type id"));
    }
    auto value = json_counter(counter, "version counter");
    if (!value.has_value()) {
      return qcore::result<parsed_store_state>::err(value.error());
    }
    state.versions[type_id] = value.value();
  }
  auto revocation_value = json_counter(*revocation, "last_revocation_check");
  if (!revocation_value.has_value()) {
    return qcore::result<parsed_store_state>::err(revocation_value.error());
  }
  state.last_revocation_check =
      static_cast<std::int64_t>(revocation_value.value());
  return qcore::result<parsed_store_state>::ok(std::move(state));
}

}  // namespace

namespace detail {

// store_file_lock implementation (detail seam, store_file_lock.hpp).
// The retry sequence — up to kMaxLockAttempts try_lock calls with a
// kLockRetrySleepMs sleep between contention failures — is asserted
// through the injected-backend overload by the Step 4 tests; the
// production overload below is the real backend, unchanged.
qcore::result<store_file_lock> store_file_lock::acquire(
    const std::filesystem::path& store_path) {
  return acquire(store_path, default_io_backend());
}

qcore::result<store_file_lock> store_file_lock::acquire(
    const std::filesystem::path& store_path, io_backend& backend) {
  std::filesystem::path lock_path = store_path;
  lock_path += ".lock";
  auto opened = backend.open_lock_file(lock_path);
  if (!opened.has_value()) {
    return qcore::result<store_file_lock>::err(opened.error());
  }
  auto handle = std::move(opened).take_value();
  constexpr int kMaxLockAttempts = 100;
  constexpr int kLockRetrySleepMs = 5;
  for (int attempt = 0; attempt < kMaxLockAttempts; ++attempt) {
    auto locked = backend.try_lock(handle);
    if (locked.has_value()) {
      store_file_lock guard;
      guard.handle_ = std::move(handle);
      guard.backend_ = &backend;
      return qcore::result<store_file_lock>::ok(std::move(guard));
    }
    if (locked.error().code != errors::kStorageAlreadyRunning ||
        attempt + 1 == kMaxLockAttempts) {
      (void)backend.close(handle);
      return qcore::result<store_file_lock>::err(locked.error());
    }
    backend.sleep_ms(kLockRetrySleepMs);
  }
  (void)backend.close(handle);
  return qcore::result<store_file_lock>::err(
      io_failed("failed to acquire rollback store lock"));
}

void store_file_lock::release() noexcept {
  if (!handle_) {
    return;
  }
  try {
    io_backend& backend =
        backend_ != nullptr ? *backend_ : default_io_backend();
    (void)backend.unlock(handle_);
    (void)backend.close(handle_);
  } catch (...) {
    // Best-effort release in noexcept destructor/move.
    (void)0;
  }
  backend_ = nullptr;
}

rollback_store_hooks get_rollback_store_hooks() noexcept {
  const std::lock_guard<std::mutex> lock(hooks_mutex());
  return hooks_storage();
}

void set_rollback_store_hooks(rollback_store_hooks hooks) noexcept {
  const std::lock_guard<std::mutex> lock(hooks_mutex());
  hooks_storage() = hooks;
}

}  // namespace detail

qcore::result<std::unique_ptr<persistent_rollback_guard>>
persistent_rollback_guard::open(const std::filesystem::path& path) {
  auto guard = std::make_unique<persistent_rollback_guard>();
  guard->path_ = path;

  auto raw = read_store_file_bounded_no_reparse(path);
  if (!raw.has_value()) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(
        raw.error());
  }
  const read_store_result& read_result = raw.value();
  if (!read_result.exists) {
    // Truly missing file: first run with empty state.
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::ok(
        std::move(guard));
  }

  auto decoded = decode_store_envelope(read_result.bytes);
  if (!decoded.has_value()) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(
        decoded.error());
  }
  parsed_store_state state = std::move(decoded).take_value();
  guard->versions_ = std::move(state.versions);
  guard->last_revocation_check_ = state.last_revocation_check;
  return qcore::result<std::unique_ptr<persistent_rollback_guard>>::ok(
      std::move(guard));
}

qcore::result<void> persistent_rollback_guard::reload_and_merge_locked() {
  auto raw = read_store_file_bounded_no_reparse(path_);
  if (!raw.has_value()) {
    return qcore::result<void>::err(raw.error());
  }
  const read_store_result& read_result = raw.value();
  if (!read_result.exists) {
    return qcore::result<void>::ok();
  }
  auto decoded = decode_store_envelope(read_result.bytes);
  if (!decoded.has_value()) {
    return qcore::result<void>::err(decoded.error());
  }
  const parsed_store_state disk_state = std::move(decoded).take_value();
  for (const auto& [type_id, disk_version] : disk_state.versions) {
    auto it = versions_.find(type_id);
    if (it == versions_.end()) {
      versions_.emplace(type_id, disk_version);
    } else if (disk_version > it->second) {
      it->second = disk_version;
    }
  }
  if (disk_state.last_revocation_check > last_revocation_check_) {
    last_revocation_check_ = disk_state.last_revocation_check;
  }
  return qcore::result<void>::ok();
}

qcore::result<void> persistent_rollback_guard::persist_locked() const {
  qcore::json::value::object_type versions;
  for (const auto& [type_id, counter] : versions_) {
    versions.emplace_back(
        type_id, qcore::json::value::number(static_cast<double>(counter)));
  }
  qcore::json::value::object_type root;
  root.emplace_back("versions",
                    qcore::json::value::object(std::move(versions)));
  root.emplace_back("last_revocation_check",
                    qcore::json::value::number(
                        static_cast<double>(last_revocation_check_)));
  std::string text = qcore::json::value::object(std::move(root)).to_string();
  // SEC-14: wipe the serialized JSON buffer on both success and failure paths.
  const qcore::scope_exit wipe_text(
      [&text]() noexcept { wipe_memory(text.data(), text.size()); });

  auto envelope = protect_bytes(std::span<const std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
  if (!envelope.has_value()) {
    return qcore::result<void>::err(envelope.error());
  }
  return write_file_atomic(path_, envelope.value());
}

qcore::result<std::uint64_t> persistent_rollback_guard::highest_seen(
    std::string_view payload_type) const {
  if (!valid_payload_type_id(payload_type)) {
    return qcore::result<std::uint64_t>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "invalid payload type id", kCategory));
  }
  const std::lock_guard<std::mutex> lock(mutex_);
  // D-35: a verify-only caller must not accept a version another
  // live instance already committed. Take the store file lock and
  // read the on-disk state fresh before answering, so the returned
  // counter is the max of memory and disk (the same merge
  // reload_and_merge_locked performs for record_seen). The merge is
  // computed into locals because this accessor is const.
  auto file_lock = detail::store_file_lock::acquire(path_);
  if (!file_lock.has_value()) {
    return qcore::result<std::uint64_t>::err(file_lock.error());
  }
  std::uint64_t highest = 0;
  const auto memory_it = versions_.find(payload_type);
  if (memory_it != versions_.end()) {
    highest = memory_it->second;
  }
  auto raw = read_store_file_bounded_no_reparse(path_);
  if (!raw.has_value()) {
    return qcore::result<std::uint64_t>::err(raw.error());
  }
  const read_store_result& read_result = raw.value();
  if (read_result.exists) {
    auto decoded = decode_store_envelope(read_result.bytes);
    if (!decoded.has_value()) {
      return qcore::result<std::uint64_t>::err(decoded.error());
    }
    const parsed_store_state disk_state = std::move(decoded).take_value();
    const auto disk_it = disk_state.versions.find(payload_type);
    if (disk_it != disk_state.versions.end() && disk_it->second > highest) {
      highest = disk_it->second;
    }
  }
  return qcore::result<std::uint64_t>::ok(highest);
}

qcore::result<void> persistent_rollback_guard::record_seen(
    std::string_view payload_type, std::uint64_t version) {
  if (!valid_payload_type_id(payload_type)) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "invalid payload type id", kCategory));
  }
  if (version > static_cast<std::uint64_t>(kMaxExactJsonInt64)) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "version exceeds storable counter range", kCategory));
  }
  if (version == 0U) {
    // F-01: version 0 is malformed input (kInvalidArgument, as in
    // verify()/D-40), not a rollback attack — with current == 0 the
    // version <= current path below would otherwise report it as
    // kSecurityRollbackRejected.
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "payload version must be > 0",
        kCategory));
  }

  const std::lock_guard<std::mutex> lock(mutex_);
  auto file_lock = detail::store_file_lock::acquire(path_);
  if (!file_lock.has_value()) {
    return qcore::result<void>::err(file_lock.error());
  }
  auto synced = reload_and_merge_locked();
  if (!synced.has_value()) {
    return synced;
  }

  const auto it = versions_.find(payload_type);
  const std::uint64_t current = it == versions_.end() ? 0U : it->second;
  if (version <= current) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::security::errors::kSecurityRollbackRejected,
        "version " + std::to_string(version) +
            " does not exceed highest seen " + std::to_string(current),
        kCategory));
  }
  const bool existed = (it != versions_.end());
  const std::string key(payload_type);
  versions_[key] = version;
  auto persisted = persist_locked();
  if (!persisted.has_value()) {
    // Roll the in-memory state back: an unpersisted record must not count.
    if (!existed) {
      versions_.erase(key);
    } else {
      versions_[key] = current;
    }
    return qcore::result<void>::err(persisted.error());
  }
  return qcore::result<void>::ok();
}

std::int64_t persistent_rollback_guard::last_revocation_check() const noexcept {
  const std::lock_guard<std::mutex> lock(mutex_);
  return last_revocation_check_;
}

qcore::result<void> persistent_rollback_guard::record_revocation_check(
    std::int64_t unix_seconds) {
  if (unix_seconds < 0) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "revocation timestamp must not be negative", kCategory));
  }
  if (unix_seconds > kMaxExactJsonInt64) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "revocation timestamp exceeds storable counter range", kCategory));
  }

  const std::lock_guard<std::mutex> lock(mutex_);
  auto file_lock = detail::store_file_lock::acquire(path_);
  if (!file_lock.has_value()) {
    return qcore::result<void>::err(file_lock.error());
  }
  auto synced = reload_and_merge_locked();
  if (!synced.has_value()) {
    return synced;
  }

  // D-19: last-write-wins. The old monotonic rejection wedged
  // the store permanently after one forward clock excursion:
  // evaluate_revocation_policy fails closed while the clock
  // precedes the stored timestamp, and the corrective write
  // (a lower, true timestamp) was refused. The anti-grace
  // property lives at read time (evaluate fails closed when
  // the stored value is ahead of the clock), not in this
  // write — a forged "now" is an increase and was always
  // accepted anyway.
  const std::int64_t previous = last_revocation_check_;
  last_revocation_check_ = unix_seconds;
  auto persisted = persist_locked();
  if (!persisted.has_value()) {
    last_revocation_check_ = previous;
    return qcore::result<void>::err(persisted.error());
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::storage
