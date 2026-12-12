#pragma once

// Activation records (ORDER 54, Stage 1, PR 1).
//
// A second process (shell extension, protocol handler, or the app itself)
// asks the running host to open a document by dropping one small JSON
// record file into an activation root directory the caller supplies. The
// host consumes records with take_record(), which deletes each record
// before returning it, so a record can never be replayed. This header is
// the whole Stage 1 surface: record shape, validation, atomic write,
// consume, startup sweep, in-memory dedupe, and bounded delivery. It does
// not parse command lines, register protocols, or hand anything to the
// app; those belong to later PRs of ORDER 54.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "qcore/json/json.hpp"
#include "qcore/result.hpp"

namespace qcore::host {

// Error codes for activation records, in the host's own block 9000-9099
// (docs/ENGINE_API.md section 2). The WebView host errors take 9001-9002
// (webview.hpp); activation takes the next codes, 9003-9010. These were
// 1003-1010, inside the range the IPC codes had already claimed.
inline constexpr int kActivationBadRecord = 9003;
inline constexpr int kActivationRecordTooLarge = 9004;
inline constexpr int kActivationTooOld = 9005;
inline constexpr int kActivationBadNonce = 9006;
inline constexpr int kActivationBadPath = 9007;
inline constexpr int kActivationBadOrigin = 9008;
inline constexpr int kActivationUnsupportedVersion = 9009;
inline constexpr int kActivationDeliveryTimeout = 9010;

inline constexpr int kActivationSchemaVersion = 1;
inline constexpr std::size_t kActivationMaxRecordBytes = 4096;
inline constexpr std::chrono::seconds kActivationMaxAge{60};
inline constexpr std::chrono::milliseconds kActivationDedupeWindow{2000};
inline constexpr std::chrono::milliseconds kActivationDefaultWait{2000};

// The v1 activation request. Exactly these eight fields are serialized;
// a record carrying any other field is malformed in v1.
struct activation_request {
  int schema_version = kActivationSchemaVersion;
  std::string action = "open";
  std::string path;             // absolute path, UTF-8 text
  std::string doc_type;         // reverse-DNS type, may be empty
  std::string origin;           // "shell", "protocol", or "internal"
  std::string requesting_pid;   // decimal digits only
  std::string requested_utc;    // ISO-8601 UTC, e.g. 2026-12-07T15:20:00Z
  std::string nonce;            // exactly 32 lowercase hex characters

  friend bool operator==(const activation_request&,
                         const activation_request&) = default;
};

// --- Pure validation helpers (no I/O, deterministic) ---------------------

// The absolute-path rule lives in one place for the whole tree:
// qcore::is_absolute_path_utf8 (qcore/path_text.hpp). The host's own copy
// was removed so activation, path containment and the worker cannot drift
// apart again.

// Reverse-DNS doc-type grammar: 3-6 dot-separated segments, total length
// at most 96 characters. Each segment is non-empty, uses only lowercase
// letters, digits, and hyphens, and neither starts nor ends with a
// hyphen. The empty string is not a valid doc type; callers treat empty
// as "unspecified" before consulting this helper.
[[nodiscard]] bool is_valid_doc_type(std::string_view doc_type) noexcept;

// True when `nonce` is exactly 32 lowercase hex characters.
[[nodiscard]] bool is_valid_nonce(std::string_view nonce) noexcept;

// Strict ISO-8601 UTC parse: YYYY-MM-DDTHH:MM:SSZ, with optional
// fractional seconds ".fff" (1-3 digits) before the Z. Offsets other
// than Z are rejected, as are impossible dates and leap seconds.
[[nodiscard]] std::optional<std::chrono::system_clock::time_point>
parse_iso8601_utc(std::string_view text) noexcept;

// Formats as YYYY-MM-DDTHH:MM:SSZ (second precision, UTC).
[[nodiscard]] std::string format_iso8601_utc(
    std::chrono::system_clock::time_point when);

// Validates every field of `request` against the v1 rules, in this
// order, failing at the first violation: schema_version supported
// (kActivationUnsupportedVersion), action is "open"
// (kActivationBadRecord), path non-empty and absolute
// (kActivationBadPath), path free of control characters below 0x20 and
// 0x7F (kActivationBadPath), doc_type grammar when non-empty
// (kActivationBadRecord), origin known (kActivationBadOrigin),
// requesting_pid decimal digits (kActivationBadRecord), requested_utc
// parses and is within the last 60 seconds at `now` — an age of exactly
// 60 seconds is accepted, an older record fails with
// kActivationTooOld, and a timestamp in the future fails with
// kActivationBadRecord — and finally the nonce format
// (kActivationBadNonce).
[[nodiscard]] result<void> validate_activation_request(
    const activation_request& request,
    std::chrono::system_clock::time_point now);

// --- Record serialization ------------------------------------------------

// Serializes as one flat JSON object via qcore-json. A serialized record
// larger than kActivationMaxRecordBytes fails with
// kActivationRecordTooLarge; records are never truncated.
[[nodiscard]] result<std::string> serialize_activation_request(
    const activation_request& request);

// Parses and validates one record's bytes. The size cap is checked
// first (kActivationRecordTooLarge), then the JSON shape (a flat object
// with exactly the v1 fields; anything else is kActivationBadRecord),
// then the field rules of validate_activation_request().
[[nodiscard]] result<activation_request> parse_activation_record(
    std::string_view bytes, std::chrono::system_clock::time_point now);

// "qact-<nonce>.qrec" for a valid nonce; the only name a record file
// may carry in the activation root.
[[nodiscard]] std::string activation_record_file_name(std::string_view nonce);

// True when `name` matches the record pattern qact-<32 lowercase
// hex>.qrec exactly. Anything else in the root is not a record.
[[nodiscard]] bool is_activation_record_file_name(
    std::string_view name) noexcept;

// --- File operations ------------------------------------------------------

// Writes `request` as a record file directly in `root`, atomically: the
// bytes land in a temporary file in the same directory through
// qcore::storage::write_file_atomic and are then renamed onto the final
// qact-<nonce>.qrec name, so a reader never observes a partial record.
// Returns the final record path. The request is serialized (with the
// size cap enforced) but not field-validated here; deliver_activation()
// is the validating entry point.
[[nodiscard]] result<std::filesystem::path> write_activation_record(
    const std::filesystem::path& root, const activation_request& request);

// Consumes at most one record from `root`: reads the first record file
// (in file-name order), deletes it, and only then validates and returns
// the request. A record that fails validation is deleted too, the
// failure is logged with the file name only (never the claimed path),
// and the validation error is returned. Returns std::nullopt when no
// record file is present; files that do not match the record pattern
// are ignored and left in place.
//
// A record that cannot be READ is the exception: it is left in place, the
// reading code's message is logged beside the error code, and the read error
// is returned, so the next poll tick tries again. Deleting it would turn a
// transient failure - another process holding the file open for a moment -
// into a lost request. sweep_activation_dir still deletes anything older than
// kActivationMaxAge, so a permanently unreadable record is swept rather than
// retried forever.
[[nodiscard]] result<std::optional<activation_request>> take_record(
    const std::filesystem::path& root,
    std::chrono::system_clock::time_point now);

// Real-clock convenience overload of take_record().
[[nodiscard]] result<std::optional<activation_request>> take_record(
    const std::filesystem::path& root);

// Startup sweep: deletes every qact-*.qrec file in `root` that is older
// than 60 seconds at `now` and returns how many were deleted. Age comes
// from the record's requested_utc when the file parses far enough to
// read it, and from the file's modification time otherwise (the robust
// choice for unparseable files). Files that do not match the pattern
// are untouched. The deleted count is logged.
[[nodiscard]] result<std::size_t> sweep_activation_dir(
    const std::filesystem::path& root,
    std::chrono::system_clock::time_point now);

// Real-clock convenience overload of sweep_activation_dir().
[[nodiscard]] result<std::size_t> sweep_activation_dir(
    const std::filesystem::path& root);

// Generates a fresh nonce: 32 lowercase hex characters from the engine's
// secure-random facility (CNG on Windows).
[[nodiscard]] result<std::string> generate_activation_nonce();

// Delivers one activation request and proves consumption: fills the
// nonce with a fresh generated value (always), fills requesting_pid and
// requested_utc from this process and the current UTC time when the
// caller leaves them empty, validates the completed request, writes the
// record atomically, and then waits up to `wait` for the record file to
// disappear. Success means a consumer took the record; write alone is
// never success. If the file is still present when the bound expires,
// kActivationDeliveryTimeout is returned and the record is left in place
// for the startup sweep.
[[nodiscard]] result<void> deliver_activation(
    const std::filesystem::path& root, const activation_request& request,
    std::chrono::milliseconds wait);

// deliver_activation() with the default 2000 ms wait.
[[nodiscard]] result<void> deliver_activation(
    const std::filesystem::path& root, const activation_request& request);

// In-memory dedupe by path within a 2-second window: two records for
// the same path inside the window produce one open. The window is
// anchored at the last accepted open; a suppressed record does not
// extend it. State is a single path plus its last-open time and does
// not survive restart, by design.
class activation_dedupe {
 public:
  // True when an open for `path` at `now` should proceed (and records
  // it as the last open); false when it is a duplicate inside the
  // window.
  [[nodiscard]] bool should_open(
      std::string_view path, std::chrono::system_clock::time_point now);

  void reset() noexcept;

 private:
  std::string last_path_;
  std::optional<std::chrono::system_clock::time_point> last_open_;
};

// --- Pending activation state & bridge payload (ORDER 54, Stage 1, PR 3) ---

// Flat payload carried by the host.document_open bridge event and the
// host.get_pending_document response (ORDER 54 rule 48). Exactly these five
// flat fields — no arrays, because the bridge rejects them.
struct pending_document {
  bool present = false;
  std::string path;
  std::string doc_type;
  std::string origin;
  std::string reason;

  friend bool operator==(const pending_document&,
                         const pending_document&) = default;
};

// Serializes `doc` as the flat five-field JSON object expected by
// host.document_open and host.get_pending_document.
[[nodiscard]] qcore::json::value document_open_payload(
    const pending_document& doc);

// Holds at most one pending activation in memory until the UI acknowledges
// it (ORDER 54 rules 49-51). Reading via get() does not clear it so a
// page reload receives the same document again; ack() clears it and a
// second ack() is harmless.
class pending_activation_state {
 public:
  void set(const activation_request& request);
  void set(pending_document doc);
  [[nodiscard]] bool has_pending() const noexcept;
  [[nodiscard]] pending_document get() const;
  bool ack() noexcept;

 private:
  std::optional<pending_document> pending_;
};

// Validates and secures `activation_root` at host startup (ORDER 54
// rules 55-56):
//   - Empty path: returns ok(false) — activation is disabled and nothing
//     is created or read.
//   - Non-empty path: ensures the directory exists and is secured before
//     any record is read, returning ok(true) on success or a named error
//     on failure (never a silent disable).
[[nodiscard]] result<bool> prepare_activation_root(
    const std::filesystem::path& activation_root);

// One activation poll tick (ORDER 54 rules 30, 53, 57):
//   - Empty `root`: returns std::nullopt without touching the filesystem.
//   - Scans `root` once and consumes at most one record via take_record().
//   - Records failing validation are already deleted and logged (file name
//     only, never claimed path) by take_record(); no event is emitted.
//   - Duplicate paths within the dedupe window are suppressed.
[[nodiscard]] std::optional<activation_request> poll_activation_once(
    const std::filesystem::path& root, activation_dedupe& dedupe,
    std::chrono::system_clock::time_point now);

// Real-clock convenience overload of poll_activation_once().
[[nodiscard]] std::optional<activation_request> poll_activation_once(
    const std::filesystem::path& root, activation_dedupe& dedupe);

}  // namespace qcore::host
