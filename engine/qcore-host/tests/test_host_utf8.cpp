// GTest suite for the shared UTF-8 <-> UTF-16 helper
// (engine/qcore-host/src/detail/utf8.hpp — Phase 03, Step 3 hardening,
// Wave 3 item 5). Headless: the helper is portable (no Win32 calls), so
// these tests run on Linux and in CI.
//
// THE EXACT NON-ASCII PATH UNDER TEST:
//   C:\Users\قاسم\Documents\QASSIMZ\host\WebView2
// ("قاسم" = U+0642 U+0627 U+0633 U+0645.) The string is built from
// explicit UTF-8 byte escapes below, NOT from raw Arabic in a narrow
// literal: MSVC has no /utf-8 flag in this repo, so a raw-Arabic narrow
// literal would depend on the compiler's source charset, while \x
// escapes are the exact bytes on every compiler. A comment may show the
// readable form; no test assertion depends on a raw literal.
//
// THE LOSSY-VARIANT EVIDENCE (Utf8.LossyWideningCorruptsArabicPath):
// the test defines the two classic lossy conversions — naive
// char->wchar_t zero-extension, and CP_ACP-style "unrepresentable byte
// becomes '?'" replacement — and asserts BOTH corrupt the Arabic path
// (the zero-extended form does not round-trip, the '?' form loses the
// name entirely), while the helper round-trips it exactly. If production
// ever regressed to either lossy conversion, this test fails.
#include "gtest/gtest.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "detail/utf8.hpp"

namespace {

// "قاسم" (U+0642 U+0627 U+0633 U+0645) as explicit UTF-8 bytes:
//   ق U+0642 -> D9 82 | ا U+0627 -> D8 A7
//   س U+0633 -> D8 B3 | م U+0645 -> D9 85
inline constexpr const char* kQassimUtf8 = "\xD9\x82\xD8\xA7\xD8\xB3\xD9\x85";
// U+1F600 (grinning face) as explicit UTF-8 bytes: F0 9F 98 80.
inline constexpr const char* kGrinningFaceUtf8 = "\xF0\x9F\x98\x80";

// The exact non-ASCII path under test (item 5):
// C:\Users\قاسم\Documents\QASSIMZ\host\WebView2
inline constexpr std::string_view kArabicPath =
    "C:\\Users\\" "\xD9\x82\xD8\xA7\xD8\xB3\xD9\x85"
    "\\Documents\\QASSIMZ\\host\\WebView2";

// The classic lossy conversion: zero-extend every UTF-8 byte into a
// wchar_t (the bug of passing a UTF-8 char* where UTF-16 was required,
// or of casting char to wchar_t). For ASCII it looks correct; for any
// multi-byte sequence it produces garbage code units.
std::wstring naive_widen(std::string_view text) {
  std::wstring out;
  out.reserve(text.size());
  for (const char c : text) {
    out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  }
  return out;
}

// The CP_ACP-style lossy conversion: every byte that is not plain ASCII
// becomes '?' (what MultiByteToWideChar with CP_ACP / a best-fit
// fallback does to bytes it cannot represent).
std::string acp_lossy(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (static_cast<unsigned char>(c) >= 0x80) {
      c = '?';
    }
  }
  return out;
}

}  // namespace

TEST(Utf8, AsciiRoundTrips) {
  const std::string text = "QASSIMZ Host";
  const auto wide = qcore::host::detail::utf8_to_wide(text);
  ASSERT_TRUE(wide.has_value());
  const auto back = qcore::host::detail::wide_to_utf8(wide.value());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back.value(), text);
  const auto utf16 = qcore::host::detail::utf8_to_utf16(text);
  ASSERT_TRUE(utf16.has_value());
  const auto back16 = qcore::host::detail::utf16_to_utf8(utf16.value());
  ASSERT_TRUE(back16.has_value());
  EXPECT_EQ(back16.value(), text);
}

TEST(Utf8, ArabicPathRoundTripsViaWide) {
  // The exact path string under test:
  // C:\Users\قاسم\Documents\QASSIMZ\host\WebView2
  const auto wide = qcore::host::detail::utf8_to_wide(kArabicPath);
  ASSERT_TRUE(wide.has_value());
  const auto back = qcore::host::detail::wide_to_utf8(wide.value());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back.value(), kArabicPath);
}

TEST(Utf8, ArabicPathRoundTripsViaUtf16) {
  const auto utf16 = qcore::host::detail::utf8_to_utf16(kArabicPath);
  ASSERT_TRUE(utf16.has_value());
  // "قاسم" is four BMP code points: no surrogates, one unit each.
  // The whole path is 49 UTF-8 bytes -> 45 UTF-16 units (4 Arabic chars
  // are 2 bytes each in UTF-8, 1 unit each in UTF-16).
  EXPECT_EQ(utf16.value().size(), std::size_t{45});
  const auto back = qcore::host::detail::utf16_to_utf8(utf16.value());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back.value(), kArabicPath);
}

TEST(Utf8, ArabicPathRoundTripsViaFilesystemPath) {
  const auto path = qcore::host::detail::utf8_to_path(kArabicPath);
  ASSERT_TRUE(path.has_value());
  const auto back = qcore::host::detail::path_to_utf8(path.value());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back.value(), kArabicPath);
}

TEST(Utf8, AstralPlaneNeedsSurrogatePair) {
  const std::string text = kGrinningFaceUtf8;  // U+1F600, one code point.
  const auto utf16 = qcore::host::detail::utf8_to_utf16(text);
  ASSERT_TRUE(utf16.has_value());
  ASSERT_EQ(utf16.value().size(), std::size_t{2});
  EXPECT_EQ(utf16.value()[0], static_cast<char16_t>(0xD83D));
  EXPECT_EQ(utf16.value()[1], static_cast<char16_t>(0xDE00));
  const auto back = qcore::host::detail::utf16_to_utf8(utf16.value());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back.value(), text);
  // The wide form round-trips the astral character too.
  const auto wide = qcore::host::detail::utf8_to_wide(text);
  ASSERT_TRUE(wide.has_value());
  const auto back_wide = qcore::host::detail::wide_to_utf8(wide.value());
  ASSERT_TRUE(back_wide.has_value());
  EXPECT_EQ(back_wide.value(), text);
}

TEST(Utf8, MixedScriptRoundTrips) {
  const std::string text = std::string("QASSIMZ ") + kQassimUtf8 + " " +
                           kGrinningFaceUtf8 + " Host";
  const auto wide = qcore::host::detail::utf8_to_wide(text);
  ASSERT_TRUE(wide.has_value());
  const auto back = qcore::host::detail::wide_to_utf8(wide.value());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back.value(), text);
  const auto path = qcore::host::detail::utf8_to_path(text);
  ASSERT_TRUE(path.has_value());
  const auto back_path = qcore::host::detail::path_to_utf8(path.value());
  ASSERT_TRUE(back_path.has_value());
  EXPECT_EQ(back_path.value(), text);
}

TEST(Utf8, EmptyConvertsToEmpty) {
  const auto wide = qcore::host::detail::utf8_to_wide("");
  ASSERT_TRUE(wide.has_value());
  EXPECT_TRUE(wide.value().empty());
  const auto back = qcore::host::detail::wide_to_utf8(L"");
  ASSERT_TRUE(back.has_value());
  EXPECT_TRUE(back.value().empty());
  const auto path = qcore::host::detail::utf8_to_path("");
  ASSERT_TRUE(path.has_value());
  EXPECT_TRUE(path.value().empty());
}

TEST(Utf8, RejectsTruncatedSequence) {
  // "ق" cut after its first byte (D9 alone), and a 3-byte lead with one
  // continuation missing (E2 82 alone).
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("\xD9").has_value());
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("\xE2\x82").has_value());
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("\xF0\x9F\x98").has_value());
}

TEST(Utf8, RejectsOverlongEncoding) {
  // '/' (U+002F) written long: C0 AF (2-byte overlong) and E0 80 AF
  // (3-byte overlong). A decoder that accepted these would be a
  // security hole (overlong '/' bypassing path checks).
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("\xC0\xAF").has_value());
  EXPECT_FALSE(
      qcore::host::detail::utf8_to_wide("\xE0\x80\xAF").has_value());
  EXPECT_FALSE(
      qcore::host::detail::utf8_to_wide("\xF0\x80\x80\xAF").has_value());
}

TEST(Utf8, RejectsUtf8EncodedSurrogate) {
  // U+D800 written as a 3-byte UTF-8 sequence (ED A0 80). Surrogates
  // are not scalar values and must never appear in UTF-8.
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("\xED\xA0\x80").has_value());
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("\xED\xBF\xBF").has_value());
}

TEST(Utf8, RejectsStrayContinuationByte) {
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("\x80").has_value());
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("a\x80").has_value());
  EXPECT_FALSE(qcore::host::detail::utf8_to_wide("\xC2\x41").has_value());
}

TEST(Utf8, RejectsCodePointAboveMax) {
  // U+110000 (F4 90 80 80) — one past the Unicode maximum.
  EXPECT_FALSE(
      qcore::host::detail::utf8_to_wide("\xF4\x90\x80\x80").has_value());
}

TEST(Utf8, RejectsLoneSurrogates) {
  const std::u16string lone_high{static_cast<char16_t>(0xD800)};
  EXPECT_FALSE(
      qcore::host::detail::utf16_to_utf8(lone_high).has_value());
  const std::u16string lone_low{static_cast<char16_t>(0xDC00)};
  EXPECT_FALSE(qcore::host::detail::utf16_to_utf8(lone_low).has_value());
  // A high surrogate followed by a non-surrogate is equally invalid.
  const std::u16string high_then_ascii{static_cast<char16_t>(0xD800),
                                       static_cast<char16_t>(0x0041)};
  EXPECT_FALSE(
      qcore::host::detail::utf16_to_utf8(high_then_ascii).has_value());
}

TEST(Utf8, LossyWideningCorruptsArabicPath) {
  // (1) Naive char->wchar_t zero-extension: the helper and the naive
  // form disagree on the wide string itself, and the naive form does
  // NOT round-trip — re-encoding it yields mojibake, not the path.
  const std::wstring naive = naive_widen(kArabicPath);
  const auto wide = qcore::host::detail::utf8_to_wide(kArabicPath);
  ASSERT_TRUE(wide.has_value());
  EXPECT_NE(naive, wide.value());
  const auto naive_back = qcore::host::detail::wide_to_utf8(naive);
  ASSERT_TRUE(naive_back.has_value());
  EXPECT_NE(naive_back.value(), kArabicPath);
  EXPECT_EQ(naive_back.value().find(kQassimUtf8), std::string::npos);
  // (2) CP_ACP-style '?' replacement: the name is destroyed outright —
  // no trace of "قاسم" survives, and the path no longer names the same
  // folder. A converter that did this would silently open the wrong
  // folder (or fail to find the right one).
  const std::string lossy = acp_lossy(kArabicPath);
  EXPECT_NE(lossy, kArabicPath);
  EXPECT_EQ(lossy.find(kQassimUtf8), std::string::npos);
  // Control: the helper round-trips the same path exactly.
  const auto back = qcore::host::detail::wide_to_utf8(wide.value());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back.value(), kArabicPath);
}

TEST(Utf8, ArabicDirectoryExistsOnDisk) {
  // A real non-ASCII directory on disk, built through the helper: the
  // helper must produce a path the filesystem itself accepts, and the
  // path read back must still carry the Arabic name.
  const std::string dir_name =
      std::string("qassimz-utf8-test-") + kQassimUtf8;
  const auto dir_name_path = qcore::host::detail::utf8_to_path(dir_name);
  ASSERT_TRUE(dir_name_path.has_value());
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / dir_name_path.value();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  ec.clear();
  EXPECT_TRUE(std::filesystem::create_directories(dir, ec));
  EXPECT_FALSE(ec);
  EXPECT_TRUE(std::filesystem::is_directory(dir, ec));
  EXPECT_FALSE(ec);
  const auto back = qcore::host::detail::path_to_utf8(dir);
  ASSERT_TRUE(back.has_value());
  EXPECT_NE(back.value().find(kQassimUtf8), std::string::npos);
  // And the path survives a full UTF-8 round-trip unchanged.
  const auto dir_again = qcore::host::detail::utf8_to_path(back.value());
  ASSERT_TRUE(dir_again.has_value());
  EXPECT_EQ(dir_again.value(), dir);
  std::filesystem::remove_all(dir, ec);
  EXPECT_FALSE(ec);
  EXPECT_FALSE(std::filesystem::exists(dir, ec));
}
