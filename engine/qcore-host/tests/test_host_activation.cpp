// Activation record tests (ORDER 54, Stage 1, PR 1).
//
// The pure tests run on every platform: on Windows through
// qcore-host-tests, on Linux through the portable
// qcore-host-activation-tests suite. The Win32-only tests at the bottom
// are compiled out on Linux by the _WIN32 guard, never skipped at
// runtime.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "host_test_wait.hpp"
#include "scoped_temp_tree.hpp"
#include "teardown_close_report.hpp"

#include "qcore/host/activation.hpp"
#include "qcore/logging.hpp"
#include "qcore/path_text.hpp"

#if defined(_WIN32)
#include "detail/utf8.hpp"
#include "detail/webview2_include.hpp"
#include "qcore/host/host.hpp"
#include "qcore/security/process_hardening.hpp"
#endif

// The helpers live in qcore::host::test, and the argument's namespace
// (qcore::host) does not bring them into an unqualified call. Name them once
// here so the call sites below read as the outcome they wait for.
using qcore::host::test::wait_for_startup_outcome;

namespace {

using namespace std::chrono_literals;
using qcore::host::activation_dedupe;
using qcore::host::activation_record_file_name;
using qcore::host::activation_request;
using qcore::host::deliver_activation;
using qcore::host::document_open_payload;
using qcore::host::format_iso8601_utc;
using qcore::host::generate_activation_nonce;
using qcore::is_absolute_path_utf8;
using qcore::host::is_activation_record_file_name;
using qcore::host::is_valid_doc_type;
using qcore::host::is_valid_nonce;
using qcore::host::kActivationBadNonce;
using qcore::host::kActivationBadOrigin;
using qcore::host::kActivationBadPath;
using qcore::host::kActivationBadRecord;
using qcore::host::kActivationDeliveryTimeout;
using qcore::host::kActivationRecordTooLarge;
using qcore::host::kActivationTooOld;
using qcore::host::kActivationUnsupportedVersion;
using qcore::host::parse_activation_record;
using qcore::host::parse_iso8601_utc;
using qcore::host::pending_activation_state;
using qcore::host::pending_document;
using qcore::host::poll_activation_once;
using qcore::host::prepare_activation_root;
using qcore::host::serialize_activation_request;
using qcore::host::sweep_activation_dir;
using qcore::host::take_record;
using qcore::host::validate_activation_request;
using qcore::host::write_activation_record;

constexpr std::string_view kNowText = "2026-12-07T15:20:00Z";
constexpr std::string_view kNonceA = "0123456789abcdef0123456789abcdef";
constexpr std::string_view kNonceB = "fedcba9876543210fedcba9876543210";
constexpr auto kNoTime =
    std::chrono::system_clock::time_point{std::chrono::seconds{-1}};

std::chrono::system_clock::time_point fixed_now() {
  const auto parsed = parse_iso8601_utc(kNowText);
  EXPECT_TRUE(parsed.has_value());
  return parsed.value_or(std::chrono::system_clock::time_point{});
}

activation_request valid_request() {
  activation_request request;
  request.action = "open";
  request.path = "/home/user/docs/report.qdoc";
  request.doc_type = "com.qassimz.document";
  request.origin = "shell";
  request.requesting_pid = "4242";
  request.requested_utc = "2026-12-07T15:19:30Z";
  request.nonce = std::string{kNonceA};
  return request;
}

class temp_root {
 public:
  temp_root() {
    static std::atomic<int> counter{0};
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("qcore-activation-test-" + std::to_string(stamp) + "-" +
             std::to_string(counter.fetch_add(1)));
    std::filesystem::create_directories(path_);
  }

  ~temp_root() noexcept {
    static_cast<void>(qcore::testing::remove_tree(path_));
  }

  temp_root(const temp_root&) = delete;
  temp_root& operator=(const temp_root&) = delete;
  temp_root(temp_root&&) = delete;
  temp_root& operator=(temp_root&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

void write_raw(const std::filesystem::path& file, std::string_view bytes) {
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.good());
  out << bytes;
  out.close();
  ASSERT_TRUE(out.good());
}

std::string read_raw(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  EXPECT_TRUE(in.good());
  return {std::istreambuf_iterator<char>(in),
          std::istreambuf_iterator<char>()};
}

std::vector<std::string> directory_names(const std::filesystem::path& root) {
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(root)) {
    names.push_back(entry.path().filename().string());
  }
  return names;
}

void plant_record(const std::filesystem::path& root,
                  const activation_request& request) {
  const auto text = serialize_activation_request(request);
  ASSERT_TRUE(text.has_value());
  write_raw(root / activation_record_file_name(request.nonce), text.value());
}

// --- Absolute-path helper -------------------------------------------------

TEST(ActivationPath, PosixAbsolute) {
  EXPECT_TRUE(is_absolute_path_utf8("/"));
  EXPECT_TRUE(is_absolute_path_utf8("/home/user/docs/report.qdoc"));
  EXPECT_TRUE(is_absolute_path_utf8("//server/share/report.qdoc"));
}

TEST(ActivationPath, WindowsDriveAbsolute) {
  EXPECT_TRUE(is_absolute_path_utf8("C:\\docs\\report.qdoc"));
  EXPECT_TRUE(is_absolute_path_utf8("c:/docs/report.qdoc"));
  EXPECT_TRUE(is_absolute_path_utf8("Z:\\report.qdoc"));
}

TEST(ActivationPath, WindowsUncAbsolute) {
  EXPECT_TRUE(is_absolute_path_utf8("\\\\server\\share\\report.qdoc"));
  EXPECT_TRUE(is_absolute_path_utf8("\\\\?\\C:\\docs\\report.qdoc"));
}

TEST(ActivationPath, RelativeRejected) {
  EXPECT_FALSE(is_absolute_path_utf8("docs/report.qdoc"));
  EXPECT_FALSE(is_absolute_path_utf8("./report.qdoc"));
  EXPECT_FALSE(is_absolute_path_utf8("../report.qdoc"));
  EXPECT_FALSE(is_absolute_path_utf8("report.qdoc"));
}

TEST(ActivationPath, DriveRelativeAndRootedRejected) {
  EXPECT_FALSE(is_absolute_path_utf8("C:docs\\report.qdoc"));
  EXPECT_FALSE(is_absolute_path_utf8("C:"));
  EXPECT_FALSE(is_absolute_path_utf8("\\docs\\report.qdoc"));
  EXPECT_FALSE(is_absolute_path_utf8("\\\\server"));
  EXPECT_FALSE(is_absolute_path_utf8("\\\\"));
}

TEST(ActivationPath, EmptyRejected) {
  EXPECT_FALSE(is_absolute_path_utf8(""));
}

// --- Doc-type grammar ------------------------------------------------------

TEST(ActivationDocType, AcceptsValid) {
  EXPECT_TRUE(is_valid_doc_type("com.qassimz.document"));
  EXPECT_TRUE(is_valid_doc_type("org.example.app.text"));
  EXPECT_TRUE(is_valid_doc_type("a.b.c"));
  EXPECT_TRUE(is_valid_doc_type("com.qassimz.my-doc.type2"));
  EXPECT_TRUE(is_valid_doc_type("one.two.three.four.five.six"));
}

TEST(ActivationDocType, RejectsSegmentCount) {
  EXPECT_FALSE(is_valid_doc_type("com.qassimz"));
  EXPECT_FALSE(is_valid_doc_type("single"));
  EXPECT_FALSE(is_valid_doc_type("one.two.three.four.five.six.seven"));
}

TEST(ActivationDocType, RejectsEmptySegmentsAndDots) {
  EXPECT_FALSE(is_valid_doc_type(".com.qassimz.document"));
  EXPECT_FALSE(is_valid_doc_type("com.qassimz.document."));
  EXPECT_FALSE(is_valid_doc_type("com..document"));
  EXPECT_FALSE(is_valid_doc_type(""));
}

TEST(ActivationDocType, RejectsCaseAndUnderscore) {
  EXPECT_FALSE(is_valid_doc_type("Com.qassimz.document"));
  EXPECT_FALSE(is_valid_doc_type("com.qassimz.DOCUMENT"));
  EXPECT_FALSE(is_valid_doc_type("com.qassimz.my_document"));
  EXPECT_FALSE(is_valid_doc_type("com.qassimz.doc type"));
}

TEST(ActivationDocType, RejectsHyphenEdges) {
  EXPECT_FALSE(is_valid_doc_type("com.-qassimz.document"));
  EXPECT_FALSE(is_valid_doc_type("com.qassimz-.document"));
  EXPECT_FALSE(is_valid_doc_type("com.qassimz.-"));
}

TEST(ActivationDocType, RejectsTooLong) {
  const std::string too_long = std::string(40, 'a') + "." +
                               std::string(40, 'b') + "." +
                               std::string(20, 'c');
  ASSERT_GT(too_long.size(), 96U);
  EXPECT_FALSE(is_valid_doc_type(too_long));
  const std::string exactly_max = std::string(32, 'a') + "." +
                                  std::string(32, 'b') + "." +
                                  std::string(30, 'c');
  ASSERT_EQ(exactly_max.size(), 96U);
  EXPECT_TRUE(is_valid_doc_type(exactly_max));
}

// --- Nonce format ----------------------------------------------------------

TEST(ActivationNonce, AcceptsValid) {
  EXPECT_TRUE(is_valid_nonce(kNonceA));
  EXPECT_TRUE(is_valid_nonce("00000000000000000000000000000000"));
  EXPECT_TRUE(is_valid_nonce("ffffffffffffffffffffffffffffffff"));
}

TEST(ActivationNonce, RejectsMalformed) {
  EXPECT_FALSE(is_valid_nonce("0123456789ABCDEF0123456789ABCDEF"));
  EXPECT_FALSE(is_valid_nonce("0123456789abcdef"));
  EXPECT_FALSE(is_valid_nonce("0123456789abcdef0123456789abcdef00"));
  EXPECT_FALSE(is_valid_nonce("0123456789abcdefg123456789abcdef"));
  EXPECT_FALSE(is_valid_nonce(""));
}

TEST(ActivationNonce, GeneratedNonceIsWellFormed) {
  const auto nonce = generate_activation_nonce();
  ASSERT_TRUE(nonce.has_value());
  EXPECT_TRUE(is_valid_nonce(nonce.value()));
  const auto other = generate_activation_nonce();
  ASSERT_TRUE(other.has_value());
  EXPECT_NE(nonce.value(), other.value());
}

// --- ISO-8601 time handling -------------------------------------------------

TEST(ActivationTime, ParsesEpochZero) {
  const auto parsed = parse_iso8601_utc("1970-01-01T00:00:00Z");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed.value_or(kNoTime), std::chrono::system_clock::time_point{});
}

TEST(ActivationTime, ParsesFractionalSeconds) {
  const auto whole = parse_iso8601_utc("2026-12-07T15:20:00Z");
  const auto fraction = parse_iso8601_utc("2026-12-07T15:20:00.500Z");
  ASSERT_TRUE(whole.has_value());
  ASSERT_TRUE(fraction.has_value());
  EXPECT_EQ(fraction.value_or(kNoTime) - whole.value_or(kNoTime), 500ms);
}

TEST(ActivationTime, RejectsOffsetsAndMissingZ) {
  EXPECT_FALSE(parse_iso8601_utc("2026-12-07T15:20:00+02:00").has_value());
  EXPECT_FALSE(parse_iso8601_utc("2026-12-07T15:20:00").has_value());
  EXPECT_FALSE(parse_iso8601_utc("2026-12-07 15:20:00Z").has_value());
  EXPECT_FALSE(parse_iso8601_utc("2026-12-07T15:20:00.1234Z").has_value());
}

TEST(ActivationTime, RejectsImpossibleDates) {
  EXPECT_FALSE(parse_iso8601_utc("2023-02-29T00:00:00Z").has_value());
  EXPECT_FALSE(parse_iso8601_utc("2024-02-30T00:00:00Z").has_value());
  EXPECT_FALSE(parse_iso8601_utc("2026-13-01T00:00:00Z").has_value());
  EXPECT_FALSE(parse_iso8601_utc("2026-12-07T24:00:00Z").has_value());
  EXPECT_FALSE(parse_iso8601_utc("2026-12-07T23:59:60Z").has_value());
  EXPECT_TRUE(parse_iso8601_utc("2024-02-29T00:00:00Z").has_value());
}

TEST(ActivationTime, FormatRoundTrips) {
  const auto now = fixed_now();
  EXPECT_EQ(format_iso8601_utc(now), std::string{kNowText});
  const auto reparsed = parse_iso8601_utc(format_iso8601_utc(now));
  ASSERT_TRUE(reparsed.has_value());
  EXPECT_EQ(reparsed.value_or(kNoTime), now);
}

// --- Field validation --------------------------------------------------------

TEST(ActivationValidate, AcceptsValidRequest) {
  const auto result = validate_activation_request(valid_request(), fixed_now());
  EXPECT_TRUE(result.has_value());
}

TEST(ActivationValidate, AcceptsEmptyDocTypeAndAllOrigins) {
  for (const std::string_view origin : {"shell", "protocol", "internal"}) {
    activation_request request = valid_request();
    request.doc_type.clear();
    request.origin = std::string{origin};
    EXPECT_TRUE(
        validate_activation_request(request, fixed_now()).has_value());
  }
}

TEST(ActivationValidate, UnsupportedVersion) {
  activation_request request = valid_request();
  EXPECT_EQ(request.schema_version, qcore::host::kActivationSchemaVersion);
  request.schema_version = 2;
  const auto result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationUnsupportedVersion);
}

TEST(ActivationValidate, BadAction) {
  activation_request request = valid_request();
  request.action = "close";
  const auto result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationBadRecord);
}

TEST(ActivationValidate, BadPaths) {
  for (const std::string_view path : {"", "relative/path.qdoc", "C:rel.qdoc"}) {
    activation_request request = valid_request();
    request.path = std::string{path};
    const auto result = validate_activation_request(request, fixed_now());
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, kActivationBadPath);
  }
}

TEST(ActivationValidate, ControlCharacterPath) {
  activation_request request = valid_request();
  request.path = "/home/user/bad\x01name.qdoc";
  const auto result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationBadPath);
  request.path = "/home/user/bad\x7fname.qdoc";
  const auto del_result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(del_result.has_value());
  EXPECT_EQ(del_result.error().code, kActivationBadPath);
}

TEST(ActivationValidate, BadDocType) {
  activation_request request = valid_request();
  request.doc_type = "NotReverseDns";
  const auto result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationBadRecord);
}

TEST(ActivationValidate, BadOrigin) {
  activation_request request = valid_request();
  request.origin = "browser";
  const auto result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationBadOrigin);
  request.origin.clear();
  const auto empty_result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(empty_result.has_value());
  EXPECT_EQ(empty_result.error().code, kActivationBadOrigin);
}

TEST(ActivationValidate, BadPid) {
  for (const std::string_view pid : {"", "12a3", "-1", "+42", "4 2"}) {
    activation_request request = valid_request();
    request.requesting_pid = std::string{pid};
    const auto result = validate_activation_request(request, fixed_now());
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, kActivationBadRecord);
  }
}

TEST(ActivationValidate, BadTimestampFormat) {
  activation_request request = valid_request();
  request.requested_utc = "2026-12-07 15:19:30";
  const auto result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationBadRecord);
}

TEST(ActivationValidate, AgeBoundary) {
  const auto now = fixed_now();
  activation_request request = valid_request();
  request.requested_utc = format_iso8601_utc(now - 59s);
  EXPECT_TRUE(validate_activation_request(request, now).has_value());
  // Exactly 60 seconds old is still inside the window by definition.
  request.requested_utc = format_iso8601_utc(now - 60s);
  EXPECT_TRUE(validate_activation_request(request, now).has_value());
  request.requested_utc = format_iso8601_utc(now - 61s);
  const auto too_old = validate_activation_request(request, now);
  ASSERT_FALSE(too_old.has_value());
  EXPECT_EQ(too_old.error().code, kActivationTooOld);
}

TEST(ActivationValidate, FutureTimestampRejected) {
  const auto now = fixed_now();
  activation_request request = valid_request();
  request.requested_utc = format_iso8601_utc(now + 1s);
  const auto result = validate_activation_request(request, now);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationBadRecord);
}

TEST(ActivationValidate, BadNonce) {
  activation_request request = valid_request();
  request.nonce = "0123456789ABCDEF0123456789ABCDEF";
  const auto result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationBadNonce);
}

TEST(ActivationValidate, FirstFailureWins) {
  // Unsupported version outranks a bad path: validation stops at the
  // first rule in the documented order.
  activation_request request = valid_request();
  EXPECT_EQ(request.schema_version, qcore::host::kActivationSchemaVersion);
  request.schema_version = 99;
  request.path = "relative";
  const auto result = validate_activation_request(request, fixed_now());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationUnsupportedVersion);
}

// --- Record serialization and parsing ---------------------------------------

TEST(ActivationRecord, SerializeParseRoundTrip) {
  const activation_request request = valid_request();
  const auto text = serialize_activation_request(request);
  ASSERT_TRUE(text.has_value());
  const auto parsed = parse_activation_record(text.value(), fixed_now());
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed.value(), request);
}

TEST(ActivationRecord, SerializeRejectsOversize) {
  activation_request request = valid_request();
  request.path = "/" + std::string(5000, 'a');
  const auto text = serialize_activation_request(request);
  ASSERT_FALSE(text.has_value());
  EXPECT_EQ(text.error().code, kActivationRecordTooLarge);
}

TEST(ActivationRecord, ParseRejectsOversizeAndEmpty) {
  const std::string oversize(4097, 'x');
  const auto too_large = parse_activation_record(oversize, fixed_now());
  ASSERT_FALSE(too_large.has_value());
  EXPECT_EQ(too_large.error().code, kActivationRecordTooLarge);
  const auto empty = parse_activation_record("", fixed_now());
  ASSERT_FALSE(empty.has_value());
  EXPECT_EQ(empty.error().code, kActivationBadRecord);
}

TEST(ActivationRecord, ParseRejectsMalformedJson) {
  for (const std::string_view bytes : {"{nope", "[1,2,3]", "\"text\""}) {
    const auto result = parse_activation_record(bytes, fixed_now());
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, kActivationBadRecord);
  }
}

TEST(ActivationRecord, ParseRejectsExtraAndMissingFields) {
  const auto text = serialize_activation_request(valid_request());
  ASSERT_TRUE(text.has_value());
  std::string extra = text.value();
  extra.insert(extra.size() - 1, ",\"surprise\":true");
  const auto extra_result = parse_activation_record(extra, fixed_now());
  ASSERT_FALSE(extra_result.has_value());
  EXPECT_EQ(extra_result.error().code, kActivationBadRecord);
  const std::string missing =
      "{\"schema_version\":1,\"action\":\"open\"}";
  const auto missing_result = parse_activation_record(missing, fixed_now());
  ASSERT_FALSE(missing_result.has_value());
  EXPECT_EQ(missing_result.error().code, kActivationBadRecord);
}

TEST(ActivationRecord, ParseVersionForms) {
  const auto text = serialize_activation_request(valid_request());
  ASSERT_TRUE(text.has_value());
  std::string version_two = text.value();
  const std::size_t at = version_two.find("\"schema_version\":1");
  ASSERT_NE(at, std::string::npos);
  version_two.replace(at, 18, "\"schema_version\":2");
  const auto unsupported = parse_activation_record(version_two, fixed_now());
  ASSERT_FALSE(unsupported.has_value());
  EXPECT_EQ(unsupported.error().code, kActivationUnsupportedVersion);
  std::string version_string = text.value();
  version_string.replace(at, 18, "\"schema_version\":\"1\"");
  const auto bad = parse_activation_record(version_string, fixed_now());
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error().code, kActivationBadRecord);
}

TEST(ActivationRecord, FileNamePattern) {
  EXPECT_EQ(activation_record_file_name(kNonceA),
            std::string{"qact-"} + std::string{kNonceA} + ".qrec");
  EXPECT_TRUE(is_activation_record_file_name(
      activation_record_file_name(kNonceA)));
  EXPECT_FALSE(is_activation_record_file_name("qact-short.qrec"));
  EXPECT_FALSE(is_activation_record_file_name(
      "qact-0123456789ABCDEF0123456789ABCDEF.qrec"));
  EXPECT_FALSE(is_activation_record_file_name(
      "other-0123456789abcdef0123456789abcdef.qrec"));
  EXPECT_FALSE(is_activation_record_file_name(
      "qact-0123456789abcdef0123456789abcdef.txt"));
}

// --- Writing ------------------------------------------------------------------

TEST(ActivationWrite, AtomicWriteLeavesNoTemp) {
  temp_root root;
  const auto written = write_activation_record(root.path(), valid_request());
  ASSERT_TRUE(written.has_value());
  EXPECT_TRUE(std::filesystem::exists(written.value()));
  const auto names = directory_names(root.path());
  ASSERT_EQ(names.size(), 1U);
  EXPECT_TRUE(is_activation_record_file_name(names.front()));
  const auto parsed = parse_activation_record(read_raw(written.value()),
                                              fixed_now());
  EXPECT_TRUE(parsed.has_value());
}

TEST(ActivationWrite, RejectsBadNonceAndOversize) {
  temp_root root;
  activation_request request = valid_request();
  request.nonce = "not-a-nonce";
  const auto bad_nonce = write_activation_record(root.path(), request);
  ASSERT_FALSE(bad_nonce.has_value());
  EXPECT_EQ(bad_nonce.error().code, kActivationBadNonce);
  request = valid_request();
  request.path = "/" + std::string(5000, 'b');
  const auto oversize = write_activation_record(root.path(), request);
  ASSERT_FALSE(oversize.has_value());
  EXPECT_EQ(oversize.error().code, kActivationRecordTooLarge);
  EXPECT_TRUE(directory_names(root.path()).empty());
}

// --- Consume semantics ----------------------------------------------------------

TEST(ActivationConsume, TakeValidDeletesAndReturns) {
  temp_root root;
  plant_record(root.path(), valid_request());
  const auto taken = take_record(root.path(), fixed_now());
  ASSERT_TRUE(taken.has_value());
  ASSERT_TRUE(taken.value().has_value());
  EXPECT_EQ(taken.value().value_or(activation_request{}).path, valid_request().path);
  EXPECT_TRUE(directory_names(root.path()).empty());
  const auto again = take_record(root.path(), fixed_now());
  ASSERT_TRUE(again.has_value());
  EXPECT_FALSE(again.value().has_value());
}

TEST(ActivationConsume, TakeInvalidDeletesAndErrors) {
  temp_root root;
  activation_request request = valid_request();
  request.origin = "browser";
  plant_record(root.path(), request);
  const auto taken = take_record(root.path(), fixed_now());
  ASSERT_FALSE(taken.has_value());
  EXPECT_EQ(taken.error().code, kActivationBadOrigin);
  EXPECT_TRUE(directory_names(root.path()).empty());
}

TEST(ActivationConsume, TakeOversizeDeletesAndErrors) {
  temp_root root;
  write_raw(root.path() / activation_record_file_name(kNonceA),
            std::string(5000, 'x'));
  const auto taken = take_record(root.path(), fixed_now());
  ASSERT_FALSE(taken.has_value());
  EXPECT_EQ(taken.error().code, kActivationRecordTooLarge);
  EXPECT_TRUE(directory_names(root.path()).empty());
}

TEST(ActivationConsume, TakeEmptyAndMissingRoot) {
  temp_root root;
  const auto empty = take_record(root.path(), fixed_now());
  ASSERT_TRUE(empty.has_value());
  EXPECT_FALSE(empty.value().has_value());
  const auto missing = take_record(root.path() / "does-not-exist", fixed_now());
  ASSERT_TRUE(missing.has_value());
  EXPECT_FALSE(missing.value().has_value());
}

TEST(ActivationConsume, TakeIgnoresNonMatchingFiles) {
  temp_root root;
  write_raw(root.path() / "notes.txt", "hello");
  write_raw(root.path() / "qact-short.qrec", "hello");
  write_raw(root.path() / "other.qrec", "hello");
  const auto taken = take_record(root.path(), fixed_now());
  ASSERT_TRUE(taken.has_value());
  EXPECT_FALSE(taken.value().has_value());
  EXPECT_EQ(directory_names(root.path()).size(), 3U);
}

TEST(ActivationConsume, TakeOnlyOnePerCall) {
  temp_root root;
  activation_request first = valid_request();
  first.nonce = std::string{kNonceA};
  first.path = "/home/user/docs/first.qdoc";
  activation_request second = valid_request();
  second.nonce = std::string{kNonceB};
  second.path = "/home/user/docs/second.qdoc";
  plant_record(root.path(), second);
  plant_record(root.path(), first);
  const auto one = take_record(root.path(), fixed_now());
  ASSERT_TRUE(one.has_value());
  ASSERT_TRUE(one.value().has_value());
  EXPECT_EQ(directory_names(root.path()).size(), 1U);
  const auto two = take_record(root.path(), fixed_now());
  ASSERT_TRUE(two.has_value());
  ASSERT_TRUE(two.value().has_value());
  EXPECT_NE(one.value().value_or(activation_request{}).path, two.value().value_or(activation_request{}).path);
  EXPECT_TRUE(directory_names(root.path()).empty());
}

TEST(ActivationConsume, NonceMismatchRejected) {
  temp_root root;
  activation_request request = valid_request();
  request.nonce = std::string{kNonceB};
  const auto text = serialize_activation_request(request);
  ASSERT_TRUE(text.has_value());
  write_raw(root.path() / activation_record_file_name(kNonceA), text.value());
  const auto taken = take_record(root.path(), fixed_now());
  ASSERT_FALSE(taken.has_value());
  EXPECT_EQ(taken.error().code, kActivationBadNonce);
  EXPECT_TRUE(directory_names(root.path()).empty());
}

TEST(ActivationConsume, InvalidLogNamesFileNotClaimedPath) {
  temp_root root;
  activation_request request = valid_request();
  request.path = "/claimed/secret/claimed-path-marker.qdoc";
  request.origin = "browser";
  plant_record(root.path(), request);
  const std::string file_name = activation_record_file_name(kNonceA);
  const auto before =
      qcore::logging::logger::instance().recent_breadcrumbs(100);
  const auto taken = take_record(root.path(), fixed_now());
  ASSERT_FALSE(taken.has_value());
  const auto after =
      qcore::logging::logger::instance().recent_breadcrumbs(100);
  bool saw_file_name = false;
  for (std::size_t i = before.size(); i < after.size(); ++i) {
    EXPECT_EQ(after[i].message.find("claimed-path-marker"),
              std::string::npos);
    if (after[i].message.find(file_name) != std::string::npos) {
      saw_file_name = true;
    }
  }
  EXPECT_TRUE(saw_file_name);
}

// --- Sweep ------------------------------------------------------------------------

TEST(ActivationSweep, DeletesOldByTimestampKeepsFresh) {
  temp_root root;
  const auto now = fixed_now();
  activation_request old_record = valid_request();
  old_record.requested_utc = format_iso8601_utc(now - 120s);
  plant_record(root.path(), old_record);
  activation_request fresh = valid_request();
  fresh.nonce = std::string{kNonceB};
  fresh.requested_utc = format_iso8601_utc(now - 10s);
  plant_record(root.path(), fresh);
  const auto deleted = sweep_activation_dir(root.path(), now);
  ASSERT_TRUE(deleted.has_value());
  EXPECT_EQ(deleted.value(), 1U);
  const auto names = directory_names(root.path());
  ASSERT_EQ(names.size(), 1U);
  EXPECT_EQ(names.front(), activation_record_file_name(kNonceB));
}

TEST(ActivationSweep, AgesUnparseableByMtime) {
  temp_root root;
  const std::filesystem::path old_file =
      root.path() / activation_record_file_name(kNonceA);
  const std::filesystem::path fresh_file =
      root.path() / activation_record_file_name(kNonceB);
  write_raw(old_file, "this is not json");
  write_raw(fresh_file, "this is not json either");
  const auto file_now = std::filesystem::file_time_type::clock::now();
  std::filesystem::last_write_time(old_file, file_now - 120s);
  const auto deleted = sweep_activation_dir(
      root.path(), std::chrono::system_clock::now());
  ASSERT_TRUE(deleted.has_value());
  EXPECT_EQ(deleted.value(), 1U);
  EXPECT_FALSE(std::filesystem::exists(old_file));
  EXPECT_TRUE(std::filesystem::exists(fresh_file));
}

TEST(ActivationSweep, NonMatchingFilesUntouched) {
  temp_root root;
  write_raw(root.path() / "notes.txt", "old notes");
  write_raw(root.path() / "other.qrec", "old other");
  const auto file_now = std::filesystem::file_time_type::clock::now();
  std::filesystem::last_write_time(root.path() / "notes.txt", file_now - 3600s);
  std::filesystem::last_write_time(root.path() / "other.qrec", file_now - 3600s);
  const auto deleted = sweep_activation_dir(root.path(), fixed_now());
  ASSERT_TRUE(deleted.has_value());
  EXPECT_EQ(deleted.value(), 0U);
  EXPECT_EQ(directory_names(root.path()).size(), 2U);
}

TEST(ActivationSweep, MissingRootDeletesNothing) {
  temp_root root;
  const auto deleted =
      sweep_activation_dir(root.path() / "does-not-exist", fixed_now());
  ASSERT_TRUE(deleted.has_value());
  EXPECT_EQ(deleted.value(), 0U);
}

// --- Dedupe -------------------------------------------------------------------------

TEST(ActivationDedupe, FirstOpenAlwaysAllowed) {
  activation_dedupe dedupe;
  EXPECT_TRUE(dedupe.should_open("/docs/a.qdoc", fixed_now()));
}

TEST(ActivationDedupe, SamePathWithinWindowSuppressed) {
  activation_dedupe dedupe;
  const auto now = fixed_now();
  EXPECT_TRUE(dedupe.should_open("/docs/a.qdoc", now));
  EXPECT_FALSE(dedupe.should_open("/docs/a.qdoc", now + 500ms));
  EXPECT_FALSE(dedupe.should_open("/docs/a.qdoc", now + 1999ms));
}

TEST(ActivationDedupe, SamePathAtAndAfterWindowAllowed) {
  activation_dedupe dedupe;
  const auto now = fixed_now();
  EXPECT_TRUE(dedupe.should_open("/docs/a.qdoc", now));
  EXPECT_TRUE(dedupe.should_open("/docs/a.qdoc", now + 2000ms));
  EXPECT_FALSE(dedupe.should_open("/docs/a.qdoc", now + 2500ms));
  EXPECT_TRUE(dedupe.should_open("/docs/a.qdoc", now + 4001ms));
}

TEST(ActivationDedupe, DifferentPathAllowed) {
  activation_dedupe dedupe;
  const auto now = fixed_now();
  EXPECT_TRUE(dedupe.should_open("/docs/a.qdoc", now));
  EXPECT_TRUE(dedupe.should_open("/docs/b.qdoc", now + 100ms));
  EXPECT_FALSE(dedupe.should_open("/docs/b.qdoc", now + 200ms));
}

TEST(ActivationDedupe, ResetClearsState) {
  activation_dedupe dedupe;
  const auto now = fixed_now();
  EXPECT_TRUE(dedupe.should_open("/docs/a.qdoc", now));
  dedupe.reset();
  EXPECT_TRUE(dedupe.should_open("/docs/a.qdoc", now + 100ms));
}

// --- Delivery -------------------------------------------------------------------------

namespace {

struct consumer_result {
  std::atomic<bool> done{false};
  std::optional<activation_request> request;
};

void consume_until(const std::filesystem::path& root, consumer_result& out,
                   std::chrono::milliseconds budget) {
  const auto deadline = std::chrono::steady_clock::now() + budget;
  while (std::chrono::steady_clock::now() < deadline) {
    auto taken = take_record(root);
    if (taken.has_value() && taken.value().has_value()) {
      out.request = taken.value();
      out.done.store(true);
      return;
    }
    std::this_thread::sleep_for(10ms);
  }
  out.done.store(true);
}

activation_request deliverable_request() {
  activation_request request;
  request.path = "/home/user/docs/report.qdoc";
  request.doc_type = "com.qassimz.document";
  request.origin = "internal";
  return request;
}

}  // namespace

TEST(ActivationDeliver, TimeoutWhenNoConsumer) {
  temp_root root;
  const auto result =
      deliver_activation(root.path(), deliverable_request(), 200ms);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationDeliveryTimeout);
  const auto names = directory_names(root.path());
  ASSERT_EQ(names.size(), 1U);
  EXPECT_TRUE(is_activation_record_file_name(names.front()));
}

TEST(ActivationDeliver, SucceedsWhenConsumerTakesRecord) {
  temp_root root;
  consumer_result consumed;
  std::thread consumer(consume_until, root.path(), std::ref(consumed), 8000ms);
  const auto result =
      deliver_activation(root.path(), deliverable_request(), 8000ms);
  consumer.join();
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(consumed.request.has_value());
  EXPECT_EQ(consumed.request.value_or(activation_request{}).path, deliverable_request().path);
  EXPECT_TRUE(directory_names(root.path()).empty());
}

TEST(ActivationDeliver, GeneratesNonceAndFillsDefaults) {
  temp_root root;
  consumer_result consumed;
  std::thread consumer(consume_until, root.path(), std::ref(consumed), 8000ms);
  activation_request request = deliverable_request();
  request.nonce = "caller-supplied-junk";
  const auto result = deliver_activation(root.path(), request, 8000ms);
  consumer.join();
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(consumed.request.has_value());
  EXPECT_TRUE(is_valid_nonce(consumed.request.value_or(activation_request{}).nonce));
  EXPECT_NE(consumed.request.value_or(activation_request{}).nonce, "caller-supplied-junk");
  EXPECT_FALSE(consumed.request.value_or(activation_request{}).requesting_pid.empty());
  const auto requested = parse_iso8601_utc(consumed.request.value_or(activation_request{}).requested_utc);
  ASSERT_TRUE(requested.has_value());
  EXPECT_LE(std::chrono::system_clock::now() - requested.value_or(kNoTime), 60s);
}

TEST(ActivationDeliver, BadPathFailsFastWithoutWriting) {
  temp_root root;
  activation_request request = deliverable_request();
  request.path = "relative/report.qdoc";
  const auto result = deliver_activation(root.path(), request, 200ms);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, kActivationBadPath);
  EXPECT_TRUE(directory_names(root.path()).empty());
}

// --- Stage 1 PR 3 portable tests (ORDER 54 rule 29a-d) ---------------------

TEST(ActivationPendingState, DeliveredStaysPendingUntilAckAndSecondAckIsHarmless) {
  pending_activation_state state;
  EXPECT_FALSE(state.has_pending());
  const pending_document empty_doc = state.get();
  EXPECT_FALSE(empty_doc.present);
  EXPECT_TRUE(empty_doc.path.empty());

  const activation_request req = valid_request();
  state.set(req);
  EXPECT_TRUE(state.has_pending());

  const pending_document first = state.get();
  const pending_document second = state.get();
  EXPECT_TRUE(first.present);
  EXPECT_EQ(first.path, req.path);
  EXPECT_EQ(first.doc_type, req.doc_type);
  EXPECT_EQ(first.origin, req.origin);
  EXPECT_TRUE(first.reason.empty());
  EXPECT_EQ(first, second);

  const qcore::json::value payload = document_open_payload(first);
  ASSERT_TRUE(payload.is_object());
  EXPECT_EQ(payload.as_object().size(), 5U);
  ASSERT_NE(payload.find("present"), nullptr);
  ASSERT_NE(payload.find("path"), nullptr);
  ASSERT_NE(payload.find("doc_type"), nullptr);
  ASSERT_NE(payload.find("origin"), nullptr);
  ASSERT_NE(payload.find("reason"), nullptr);
  EXPECT_EQ(payload.find("present")->as_boolean(), true);
  EXPECT_EQ(payload.find("path")->as_string(), req.path);
  EXPECT_EQ(payload.find("doc_type")->as_string(), req.doc_type);
  EXPECT_EQ(payload.find("origin")->as_string(), req.origin);
  EXPECT_EQ(payload.find("reason")->as_string(), "");

  EXPECT_TRUE(state.ack());
  EXPECT_FALSE(state.has_pending());
  EXPECT_FALSE(state.get().present);
  EXPECT_FALSE(state.ack());
}

TEST(ActivationRootValidation, EmptyActivationRootDisablesAndReadsNothing) {
  const auto prepared = prepare_activation_root(std::filesystem::path{});
  ASSERT_TRUE(prepared.has_value());
  EXPECT_FALSE(prepared.value());

  activation_dedupe dedupe;
  const auto polled =
      poll_activation_once(std::filesystem::path{}, dedupe, fixed_now());
  EXPECT_FALSE(polled.has_value());
}

TEST(ActivationRootValidation, NonDirectoryTargetFailsWithNamedError) {
  temp_root root;
  const std::filesystem::path blocking_file = root.path() / "not-a-dir";
  write_raw(blocking_file, "occupied");
  const auto prepared = prepare_activation_root(blocking_file);
  ASSERT_FALSE(prepared.has_value());
  EXPECT_NE(prepared.error().code, 0);
  EXPECT_FALSE(prepared.error().message.empty());
}

TEST(ActivationRootValidation, ValidRootIsCreatedAndSecuredBeforeFirstRead) {
  temp_root root;
  const std::filesystem::path activation_dir = root.path() / "act-root";
  EXPECT_FALSE(std::filesystem::exists(activation_dir));
  const auto prepared = prepare_activation_root(activation_dir);
  ASSERT_TRUE(prepared.has_value()) << prepared.error().to_string();
  EXPECT_TRUE(prepared.value());
  EXPECT_TRUE(std::filesystem::is_directory(activation_dir));
#if !defined(_WIN32)
  std::error_code ec;
  const auto perms = std::filesystem::status(activation_dir, ec).permissions();
  ASSERT_FALSE(ec);
  EXPECT_EQ(perms & std::filesystem::perms::group_all,
            std::filesystem::perms::none);
  EXPECT_EQ(perms & std::filesystem::perms::others_all,
            std::filesystem::perms::none);
#endif
}

TEST(ActivationPoll, ScansOnceConsumesAtMostOneAndSkipsEmptyOrStale) {
  temp_root root;
  activation_dedupe dedupe;

  // Empty directory -> no emit.
  EXPECT_FALSE(poll_activation_once(root.path(), dedupe, fixed_now()).has_value());

  // Stale-only directory -> consumed & deleted, no emit.
  activation_request stale = valid_request();
  stale.requested_utc = "2026-12-07T15:18:00Z";
  const auto stale_file = write_activation_record(root.path(), stale);
  ASSERT_TRUE(stale_file.has_value());
  EXPECT_FALSE(poll_activation_once(root.path(), dedupe, fixed_now()).has_value());
  EXPECT_FALSE(std::filesystem::exists(stale_file.value()));

  // Two valid records -> first poll consumes and emits at most one; second
  // poll consumes and emits the second.
  activation_request first_req = valid_request();
  first_req.nonce = std::string{kNonceA};
  first_req.path = "/home/user/docs/first.qdt";
  activation_request second_req = valid_request();
  second_req.nonce = std::string{kNonceB};
  second_req.path = "/home/user/docs/second.qdt";
  ASSERT_TRUE(write_activation_record(root.path(), first_req).has_value());
  ASSERT_TRUE(write_activation_record(root.path(), second_req).has_value());

  const auto first_out = poll_activation_once(root.path(), dedupe, fixed_now());
  ASSERT_TRUE(first_out.has_value());
  EXPECT_EQ(first_out.value_or(activation_request{}).path, first_req.path);
  EXPECT_EQ(directory_names(root.path()).size(), 1U);

  const auto second_out = poll_activation_once(root.path(), dedupe, fixed_now());
  ASSERT_TRUE(second_out.has_value());
  EXPECT_EQ(second_out.value_or(activation_request{}).path, second_req.path);
  EXPECT_TRUE(directory_names(root.path()).empty());
}

TEST(ActivationPoll, DedupeWindowSuppressesDuplicatePathOnPollPath) {
  temp_root root;
  activation_dedupe dedupe;

  activation_request req1 = valid_request();
  req1.nonce = std::string{kNonceA};
  activation_request req2 = valid_request();
  req2.nonce = std::string{kNonceB};
  ASSERT_TRUE(write_activation_record(root.path(), req1).has_value());
  ASSERT_TRUE(write_activation_record(root.path(), req2).has_value());

  const auto first_out = poll_activation_once(root.path(), dedupe, fixed_now());
  ASSERT_TRUE(first_out.has_value());
  EXPECT_EQ(first_out.value_or(activation_request{}).path, req1.path);

  // Inside 2-second dedupe window -> consumed from disk, suppressed from emit.
  const auto dup_out =
      poll_activation_once(root.path(), dedupe, fixed_now() + 500ms);
  EXPECT_FALSE(dup_out.has_value());
  EXPECT_TRUE(directory_names(root.path()).empty());

  // At 2-second boundary -> allowed again.
  activation_request req3 = valid_request();
  req3.nonce = "00112233445566778899aabbccddeeff";
  ASSERT_TRUE(write_activation_record(root.path(), req3).has_value());
  const auto third_out =
      poll_activation_once(root.path(), dedupe, fixed_now() + 2000ms);
  ASSERT_TRUE(third_out.has_value());
  EXPECT_EQ(third_out.value_or(activation_request{}).path, req3.path);
}

// --- Win32-only tests (compiled out on Linux, executed on Windows CI) --------

#if defined(_WIN32)

TEST(ActivationWin32, AtomicWritePublishesCompleteRecord) {
  temp_root root;
  const auto written = write_activation_record(root.path(), valid_request());
  ASSERT_TRUE(written.has_value());
  for (const std::string& name : directory_names(root.path())) {
    EXPECT_EQ(name.find(".qtmp-"), std::string::npos) << name;
  }
  const auto parsed =
      parse_activation_record(read_raw(written.value()), fixed_now());
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed.value(), valid_request());
}

TEST(ActivationWin32, ConsumeOnReadDeletesRecord) {
  temp_root root;
  const auto written = write_activation_record(root.path(), valid_request());
  ASSERT_TRUE(written.has_value());
  const auto taken = take_record(root.path(), fixed_now());
  ASSERT_TRUE(taken.has_value());
  ASSERT_TRUE(taken.value().has_value());
  EXPECT_FALSE(std::filesystem::exists(written.value()));
}

TEST(ActivationWin32, SecuredRootRoundTrip) {
  temp_root root;
  const std::filesystem::path secured = root.path() / "activation";
  const auto secured_result = qcore::security::secure_data_directory(secured);
  ASSERT_TRUE(secured_result.has_value());
  consumer_result consumed;
  std::thread consumer(consume_until, secured, std::ref(consumed), 8000ms);
  const auto result =
      deliver_activation(secured, deliverable_request(), 8000ms);
  consumer.join();
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(consumed.request.has_value());
  EXPECT_EQ(consumed.request.value_or(activation_request{}).path, deliverable_request().path);
}

TEST(ActivationWin32, TwoProcessHandoff) {
  temp_root root;
  const std::filesystem::path received = root.path() / "received.txt";
  const std::string command_line =
      std::string{"\""} + QCORE_ACTIVATION_HOLDER_PATH + "\" \"" +
      root.path().string() + "\" \"" + received.string() + "\"";
  const auto wide_command = qcore::host::detail::utf8_to_wide(command_line);
  ASSERT_TRUE(wide_command.has_value());
  std::wstring command = wide_command.value();
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process_info{};
  const BOOL created = ::CreateProcessW(
      nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
      &startup, &process_info);
  ASSERT_EQ(created, TRUE);
  qcore::security::unique_file_handle process_handle{process_info.hProcess};
  qcore::security::unique_file_handle thread_handle{process_info.hThread};
  const auto delivered =
      deliver_activation(root.path(), deliverable_request(), 10000ms);
  ASSERT_TRUE(delivered.has_value());
  const DWORD waited = ::WaitForSingleObject(
      static_cast<HANDLE>(process_handle.native_handle()), 10000);
  ASSERT_EQ(waited, WAIT_OBJECT_0);
  DWORD exit_code = 0;
  ASSERT_EQ(::GetExitCodeProcess(
                static_cast<HANDLE>(process_handle.native_handle()),
                &exit_code),
            TRUE);
  EXPECT_EQ(exit_code, 0U);
  EXPECT_EQ(read_raw(received), deliverable_request().path);
  for (const std::string& name : directory_names(root.path())) {
    EXPECT_FALSE(is_activation_record_file_name(name)) << name;
  }
}

// --- Stage 1 PR 3 Win32 host tests (ORDER 54 rule 30a-d) -------------------

namespace {

// ORDER F, corrected: a wait that expects the host to reach `running` has to
// outlast the host's startup deadline, because when startup really stalls the
// deadline is the event that explains it - a shorter wait reports the test's own
// timeout instead, which is what the first version of this did and what made a
// slow runner look like a bare 15 s failure. The publish wait lives in
// host_test_wait.hpp, sized from measurement and shared with the identity tests.
using qcore::host::test::kStartupPublishSeconds;
constexpr int kStartupRunningSeconds = 25;

template <typename Predicate>
bool wait_for_state(const Predicate& predicate, int seconds) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (!predicate() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return predicate();
}

}  // namespace

TEST(ActivationHostWin32, TimerCreatedAndKilledWithNoTickAfterTeardown) {
  temp_root root;
  struct shared_state {
    std::filesystem::path activation_dir;
    std::filesystem::path webview_dir;
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto shared = std::make_shared<shared_state>();
  shared->activation_dir = root.path() / "activation";
  shared->webview_dir = root.path() / "webview";
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder = shared->webview_dir;
    options.activation_root = shared->activation_dir;
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  qcore::host::host* host_instance = nullptr;
  std::uint64_t ticks_before_shutdown = 0;
  if (!wait_for_state(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host::create did not publish within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else if (!wait_for_state(
                 [&] {
                   return host_instance->activation_timer_ticks_for_test() > 0;
                 },
                 kStartupRunningSeconds)) {
    failure = "activation timer never ticked while running; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    ticks_before_shutdown = host_instance->activation_timer_ticks_for_test();
    static_cast<void>(host_instance->request_shutdown());
    if (!wait_for_state(
            [&] {
              return shared->exit_code.load(std::memory_order_acquire) != -1;
            },
            30)) {
      failure = "host did not shut down within 30s (phase: shutdown)";
    }
  }

  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  ASSERT_NE(shared->retired, nullptr);
  EXPECT_EQ(shared->exit_code.load(std::memory_order_acquire),
            qcore::host::kExitClean);
  EXPECT_GT(ticks_before_shutdown, 0U);
  EXPECT_TRUE(shared->retired->activation_timer_killed_for_test());
  const std::uint64_t ticks_after_shutdown =
      shared->retired->activation_timer_ticks_for_test();
  shared->retired->poll_activation_for_test();
  EXPECT_EQ(shared->retired->activation_timer_ticks_for_test(),
            ticks_after_shutdown);
  // The ordered shutdown ran, so the webview close this records is a close of a
  // live webview - the number the watchdog's 30 s censor has been hiding.
  qcore::host::test::record_teardown_close_report();
}

TEST(ActivationHostWin32, BridgeEmitsDocumentOpenWithExactFiveFlatFields) {
  temp_root root;
  struct shared_state {
    std::filesystem::path activation_dir;
    std::filesystem::path webview_dir;
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto shared = std::make_shared<shared_state>();
  shared->activation_dir = root.path() / "activation";
  shared->webview_dir = root.path() / "webview";
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder = shared->webview_dir;
    options.activation_root = shared->activation_dir;
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  qcore::host::host* host_instance = nullptr;
  std::string emitted_event;
  if (!wait_for_state(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host::create did not publish within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    const auto delivered = deliver_activation(
        shared->activation_dir, deliverable_request(), 10000ms);
    if (!delivered.has_value()) {
      failure = "deliver_activation failed: " + delivered.error().to_string();
    } else if (!wait_for_state(
                   [&] {
                     emitted_event =
                         host_instance->last_document_open_event_for_test();
                     return !emitted_event.empty();
                   },
                   10)) {
      failure = "host.document_open event was not emitted";
    }
    static_cast<void>(host_instance->request_shutdown());
    if (!wait_for_state(
            [&] {
              return shared->exit_code.load(std::memory_order_acquire) != -1;
            },
            30)) {
      failure = "host did not shut down within 30s (phase: shutdown)";
    }
  }

  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  const auto parsed = qcore::json::parse(emitted_event);
  ASSERT_TRUE(parsed.has_value()) << emitted_event;
  const qcore::json::value& env = parsed.value();
  ASSERT_TRUE(env.is_object());
  ASSERT_NE(env.find("v"), nullptr);
  ASSERT_NE(env.find("type"), nullptr);
  ASSERT_NE(env.find("payload"), nullptr);
  EXPECT_EQ(env.find("v")->as_number(), 1.0);
  EXPECT_EQ(env.find("type")->as_string(), "host.document_open");
  const qcore::json::value& payload = *env.find("payload");
  ASSERT_TRUE(payload.is_object());
  EXPECT_EQ(payload.as_object().size(), 5U);
  ASSERT_NE(payload.find("present"), nullptr);
  ASSERT_NE(payload.find("path"), nullptr);
  ASSERT_NE(payload.find("doc_type"), nullptr);
  ASSERT_NE(payload.find("origin"), nullptr);
  ASSERT_NE(payload.find("reason"), nullptr);
  EXPECT_EQ(payload.find("present")->as_boolean(), true);
  EXPECT_EQ(payload.find("path")->as_string(), deliverable_request().path);
  EXPECT_EQ(payload.find("doc_type")->as_string(),
            deliverable_request().doc_type);
  EXPECT_EQ(payload.find("origin")->as_string(), deliverable_request().origin);
  EXPECT_EQ(payload.find("reason")->as_string(), "");
  EXPECT_EQ(emitted_event.find('['), std::string::npos);
  qcore::host::test::record_teardown_close_report();
}

TEST(ActivationHostWin32, TwoProcessHandoffEndsInEmittedEvent) {
  temp_root root;
  const std::filesystem::path doc_path = root.path() / "handoff-doc.qdt";

  struct shared_state {
    std::filesystem::path activation_dir;
    std::filesystem::path webview_dir;
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<bool> on_activation_fired{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto shared = std::make_shared<shared_state>();
  shared->activation_dir = root.path() / "activation";
  shared->webview_dir = root.path() / "webview";
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder = shared->webview_dir;
    options.activation_root = shared->activation_dir;
    options.on_activation = [shared](const activation_request& /*req*/) {
      shared->on_activation_fired.store(true, std::memory_order_release);
    };
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  qcore::host::host* host_instance = nullptr;
  std::string emitted_event;
  DWORD probe_exit_code = 99;
  if (!wait_for_state(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host::create did not publish within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    const std::string command_line =
        std::string{"\""} + QCORE_ACTIVATION_HOLDER_PATH + "\" --deliver \"" +
        shared->activation_dir.string() + "\" \"" + doc_path.string() + "\"";
    const auto wide_command = qcore::host::detail::utf8_to_wide(command_line);
    if (!wide_command.has_value()) {
      failure = "utf8_to_wide failed for probe command line";
    } else {
      std::wstring command = wide_command.value();
      STARTUPINFOW startup{};
      startup.cb = sizeof(startup);
      PROCESS_INFORMATION process_info{};
      const BOOL created = ::CreateProcessW(
          nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
          &startup, &process_info);
      if (created != TRUE) {
        failure = "CreateProcessW failed for delivery probe";
      } else {
        qcore::security::unique_file_handle process_handle{
            process_info.hProcess};
        qcore::security::unique_file_handle thread_handle{
            process_info.hThread};
        const DWORD waited = ::WaitForSingleObject(
            static_cast<HANDLE>(process_handle.native_handle()), 15000);
        if (waited != WAIT_OBJECT_0) {
          failure = "delivery probe did not exit within 15s";
        } else if (::GetExitCodeProcess(
                       static_cast<HANDLE>(process_handle.native_handle()),
                       &probe_exit_code) != TRUE) {
          failure = "GetExitCodeProcess failed";
        } else if (!wait_for_state(
                       [&] {
                         emitted_event =
                             host_instance->last_document_open_event_for_test();
                         return !emitted_event.empty() &&
                                shared->on_activation_fired.load(
                                    std::memory_order_acquire);
                       },
                       10)) {
          failure = "running host did not emit host.document_open";
        }
      }
    }
    static_cast<void>(host_instance->request_shutdown());
    if (!wait_for_state(
            [&] {
              return shared->exit_code.load(std::memory_order_acquire) != -1;
            },
            30)) {
      failure = "host did not shut down within 30s (phase: shutdown)";
    }
  }

  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  EXPECT_EQ(probe_exit_code, 0U);
  EXPECT_TRUE(shared->on_activation_fired.load(std::memory_order_acquire));
  EXPECT_NE(emitted_event.find("host.document_open"), std::string::npos);
  EXPECT_NE(emitted_event.find("handoff-doc.qdt"), std::string::npos);
}

TEST(ActivationHostWin32, PendingDocumentSurvivesReloadUntilAck) {
  temp_root root;
  struct shared_state {
    std::filesystem::path activation_dir;
    std::filesystem::path webview_dir;
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<bool> configured{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto shared = std::make_shared<shared_state>();
  shared->activation_dir = root.path() / "activation";
  shared->webview_dir = root.path() / "webview";
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder = shared->webview_dir;
    options.activation_root = shared->activation_dir;
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  qcore::host::host* host_instance = nullptr;
  std::string reply_first_load;
  std::string reply_after_reload;
  std::string reply_ack;
  std::string reply_after_ack;

  const auto round_trip = [&](const std::string& id, const std::string& type,
                              std::string& out_reply) -> bool {
    host_instance->simulate_web_message_for_test(
        "{\"v\":1,\"id\":\"" + id + "\",\"type\":\"" + type +
        "\",\"payload\":{}}");
    // By id, not by "the newest reply": the loaded page sends its own
    // startup traffic and overwrites the single-slot seam.
    return wait_for_state(
        [&] {
          out_reply = host_instance->bridge_reply_for_id_for_test(id);
          return !out_reply.empty();
        },
        10);
  };

  if (!wait_for_state(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host::create did not publish within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    // Register handlers and stage the pending document on the UI thread after
    // the proof page's initial startup check so app.js cannot auto-ack before
    // the reload-persistence assertions run.
    host_instance->run_on_ui_for_test([host_instance, shared] {
      static_cast<void>(host_instance->register_handler(
          "host.get_pending_document",
          [host_instance](const qcore::host::json_value& /*payload*/) {
            return qcore::result<qcore::host::json_value>::ok(
                document_open_payload(host_instance->pending_document_state()));
          },
          qcore::host::validate_empty_payload));
      static_cast<void>(host_instance->register_handler(
          "host.ack_document_open",
          [host_instance](const qcore::host::json_value& /*payload*/) {
            const bool acked = host_instance->ack_pending_document();
            return qcore::result<qcore::host::json_value>::ok(
                qcore::host::json_value::object(
                    {{"acknowledged",
                      qcore::host::json_value::boolean(acked)}}));
          },
          qcore::host::validate_empty_payload));
      host_instance->set_pending_document(deliverable_request());
      shared->configured.store(true, std::memory_order_release);
    });
    if (!wait_for_state(
            [&] { return shared->configured.load(std::memory_order_acquire); },
            10)) {
      failure = "UI-thread setup did not complete";
    } else if (!round_trip("rel-1", "host.get_pending_document",
                           reply_first_load)) {
      failure = "first get_pending_document timed out";
    } else if (!round_trip("rel-2", "host.get_pending_document",
                           reply_after_reload)) {
      failure = "second get_pending_document (reload) timed out";
    } else if (!round_trip("rel-3", "host.ack_document_open", reply_ack)) {
      failure = "ack_document_open timed out";
    } else if (!round_trip("rel-4", "host.get_pending_document",
                           reply_after_ack)) {
      failure = "post-ack get_pending_document timed out";
    }
    static_cast<void>(host_instance->request_shutdown());
    if (!wait_for_state(
            [&] {
              return shared->exit_code.load(std::memory_order_acquire) != -1;
            },
            30)) {
      failure = "host did not shut down within 30s (phase: shutdown)";
    }
  }

  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  EXPECT_NE(reply_first_load.find("\"present\":true"), std::string::npos)
      << reply_first_load;
  EXPECT_NE(reply_after_reload.find("\"present\":true"), std::string::npos)
      << reply_after_reload;
  EXPECT_NE(reply_ack.find("\"acknowledged\":true"), std::string::npos)
      << reply_ack;
  EXPECT_NE(reply_after_ack.find("\"present\":false"), std::string::npos)
      << reply_after_ack;
}

// A record that cannot be read is left in place. Another process holding the
// record open for a moment - a virus scanner reading a file it has just seen
// created is the usual one - makes the read fail with a sharing violation, and
// deleting the record on that failure turns a moment of contention into a lost
// open request: the user double-clicks a document and nothing happens. The
// record has to survive the failed poll and open on the next one.
TEST(ActivationHostWin32, ARecordThatCannotBeReadSurvivesTheNextPoll) {
  temp_root root;
  activation_request request = valid_request();
  request.requested_utc = format_iso8601_utc(std::chrono::system_clock::now());
  const auto written =
      qcore::host::write_activation_record(root.path(), request);
  ASSERT_TRUE(written.has_value()) << written.error().to_string();
  const std::filesystem::path& record = written.value();

  // No sharing at all, which is what a scanner holds a new file with. The
  // record read fails the same way it did in the run this test exists for.
  const HANDLE holder =
      ::CreateFileW(record.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
  ASSERT_NE(holder, INVALID_HANDLE_VALUE)
      << "could not hold the record open: " << GetLastError();

  const auto blocked = qcore::host::take_record(root.path());
  ASSERT_FALSE(blocked.has_value())
      << "the read was expected to fail while the record is held open";
  EXPECT_EQ(blocked.error().code, qcore::errors::kIoError)
      << blocked.error().to_string();
  ::CloseHandle(holder);
  ASSERT_TRUE(std::filesystem::exists(record))
      << "a record that could not be read was deleted, so the open request was "
         "lost instead of retried";

  const auto taken = qcore::host::take_record(root.path());
  ASSERT_TRUE(taken.has_value()) << taken.error().to_string();
  const auto& maybe_consumed = taken.value();
  if (!maybe_consumed.has_value()) {
    ADD_FAILURE() << "the record was not consumed on the next poll";
    return;
  }
  EXPECT_EQ(maybe_consumed->path, request.path);
  EXPECT_FALSE(std::filesystem::exists(record));
}

#endif  // defined(_WIN32)

}  // namespace
