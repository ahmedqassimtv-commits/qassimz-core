// qcore::fonts::store tests (ORDER 66 section 3.2). Portable: the store is
// the Linux-portable half of the module, so these run on every job.
#include <cstdint>
#include <utility>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/fonts/errors.hpp"
#include "qcore/fonts/store.hpp"
#include "qcore/security/crypto.hpp"

namespace {

std::string hex_of(const qcore::security::sha256_digest& digest) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  for (const std::uint8_t byte : digest) {
    out.push_back(kDigits[byte >> 4]);
    out.push_back(kDigits[static_cast<std::size_t>(byte & 0x0FU)]);
  }
  return out;
}

// The content address of `bytes`: the store never trusts a caller's label.
std::string address_of(std::span<const std::uint8_t> bytes) {
  auto digest = qcore::security::sha256(bytes);
  EXPECT_TRUE(digest.has_value());
  return hex_of(digest.value());
}

std::vector<std::uint8_t> bytes_of(std::string_view text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::filesystem::path fresh_dir(std::string_view name) {
  const std::filesystem::path dir =
      std::filesystem::path(::testing::TempDir()) / ("qcore-fonts-store-" + std::string(name));
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  return dir;
}

// Stands in for a font file: the store only ever treats these as bytes.
constexpr std::string_view kFontBytes = "not really a font, but it is bytes";
constexpr std::string_view kOtherBytes = "different bytes entirely";

}  // namespace

TEST(FontsStore, PutThenReadReturnsTheBytes) {
  const auto dir = fresh_dir("roundtrip");
  auto opened = qcore::fonts::font_store::open(dir);
  ASSERT_TRUE(opened.has_value());
  qcore::fonts::font_store store = std::move(opened).take_value();

  const auto payload = bytes_of(kFontBytes);
  const auto address = address_of(payload);
  ASSERT_TRUE(store.put(address, payload).has_value());
  EXPECT_EQ(store.entry_count(), 1U);
  EXPECT_GT(store.total_bytes(), 0U);

  auto read_back = store.read(address);
  ASSERT_TRUE(read_back.has_value());
  EXPECT_EQ(read_back.value(), payload);
}

TEST(FontsStore, MaterialiseWritesThePathTheIndexNames) {
  const auto dir = fresh_dir("materialise");
  auto opened = qcore::fonts::font_store::open(dir);
  ASSERT_TRUE(opened.has_value());
  qcore::fonts::font_store store = std::move(opened).take_value();

  const auto payload = bytes_of(kFontBytes);
  const auto address = address_of(payload);
  ASSERT_TRUE(store.put(address, payload).has_value());

  auto served = store.materialise(address, qcore::fonts::font_format::ttf);
  ASSERT_TRUE(served.has_value());
  const std::filesystem::path expected = store.served_root() / "files" /
                                         address.substr(0, 2) / (address + ".ttf");
  EXPECT_EQ(served.value(), expected);
  EXPECT_TRUE(std::filesystem::exists(expected));
  std::ifstream in(expected, std::ios::binary);
  const std::string served_bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  EXPECT_EQ(served_bytes, std::string(kFontBytes));
}

TEST(FontsStore, ReleaseRemovesTheServedCopyAndKeepsThePayload) {
  const auto dir = fresh_dir("release");
  auto opened = qcore::fonts::font_store::open(dir);
  ASSERT_TRUE(opened.has_value());
  qcore::fonts::font_store store = std::move(opened).take_value();

  const auto payload = bytes_of(kFontBytes);
  const auto address = address_of(payload);
  ASSERT_TRUE(store.put(address, payload).has_value());
  auto served = store.materialise(address, qcore::fonts::font_format::otf);
  ASSERT_TRUE(served.has_value());

  ASSERT_TRUE(store.release(address, qcore::fonts::font_format::otf).has_value());
  EXPECT_FALSE(std::filesystem::exists(served.value()));
  EXPECT_TRUE(store.read(address).has_value());
  // Releasing twice is not an error.
  EXPECT_TRUE(store.release(address, qcore::fonts::font_format::otf).has_value());
}

TEST(FontsStore, EraseRemovesBothCopies) {
  const auto dir = fresh_dir("erase");
  auto opened = qcore::fonts::font_store::open(dir);
  ASSERT_TRUE(opened.has_value());
  qcore::fonts::font_store store = std::move(opened).take_value();

  const auto payload = bytes_of(kFontBytes);
  const auto address = address_of(payload);
  ASSERT_TRUE(store.put(address, payload).has_value());
  auto served = store.materialise(address, qcore::fonts::font_format::ttf);
  ASSERT_TRUE(served.has_value());

  ASSERT_TRUE(store.erase(address, qcore::fonts::font_format::ttf).has_value());
  EXPECT_FALSE(std::filesystem::exists(served.value()));
  EXPECT_EQ(store.entry_count(), 0U);
  auto read_back = store.read(address);
  ASSERT_FALSE(read_back.has_value());
  EXPECT_EQ(read_back.error().code, qcore::fonts::errors::kFontsFileMissing);
}

TEST(FontsStore, DefaultQuotaIsTwoGigabytes) {
  EXPECT_EQ(qcore::fonts::kDefaultStoreQuotaBytes, 2ULL * 1024ULL * 1024ULL * 1024ULL);
  const auto dir = fresh_dir("quota");
  auto opened = qcore::fonts::font_store::open(dir);
  ASSERT_TRUE(opened.has_value());
  qcore::fonts::font_store store = std::move(opened).take_value();
  EXPECT_EQ(store.directory(), dir);
}

TEST(FontsStoreRefusal, PutRefusesBytesThatDoNotMatchTheAddress) {
  const auto dir = fresh_dir("refuse-hash");
  auto opened = qcore::fonts::font_store::open(dir);
  ASSERT_TRUE(opened.has_value());
  qcore::fonts::font_store store = std::move(opened).take_value();

  const auto wrong_address = address_of(bytes_of(kOtherBytes));
  auto stored = store.put(wrong_address, bytes_of(kFontBytes));
  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code, qcore::fonts::errors::kFontsHashMismatch);
  EXPECT_EQ(store.entry_count(), 0U);
}

TEST(FontsStoreRefusal, ParseFormatRefusesAnUnknownFormat) {
  EXPECT_EQ(qcore::fonts::to_string(qcore::fonts::font_format::ttf), "ttf");
  EXPECT_EQ(qcore::fonts::to_string(qcore::fonts::font_format::otf), "otf");
  auto ttf = qcore::fonts::parse_format("ttf");
  ASSERT_TRUE(ttf.has_value());
  EXPECT_EQ(ttf.value(), qcore::fonts::font_format::ttf);
  auto refused = qcore::fonts::parse_format("woff2");
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, qcore::fonts::errors::kFontsIndexInvalid);
}

TEST(FontsStoreRefusal, ReadReportsAMissAsMissing) {
  const auto dir = fresh_dir("miss");
  auto opened = qcore::fonts::font_store::open(dir);
  ASSERT_TRUE(opened.has_value());
  qcore::fonts::font_store store = std::move(opened).take_value();

  const auto address = address_of(bytes_of(kFontBytes));
  auto read_back = store.read(address);
  ASSERT_FALSE(read_back.has_value());
  EXPECT_EQ(read_back.error().code, qcore::fonts::errors::kFontsFileMissing);
}

TEST(FontsStoreRefusal, ReadReportsACorruptEntryAndErasesIt) {
  const auto dir = fresh_dir("corrupt");
  auto opened = qcore::fonts::font_store::open(dir);
  ASSERT_TRUE(opened.has_value());
  qcore::fonts::font_store store = std::move(opened).take_value();

  const auto payload = bytes_of(kFontBytes);
  const auto address = address_of(payload);
  ASSERT_TRUE(store.put(address, payload).has_value());

  // Corrupt every entry file in place; index.json is the cache's own ledger
  // and is not an entry.
  std::size_t corrupted = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().filename() == "index.json") continue;
    std::ofstream out(entry.path(), std::ios::binary | std::ios::trunc);
    out << "junk";
    ++corrupted;
  }
  ASSERT_GT(corrupted, 0U);

  auto read_back = store.read(address);
  ASSERT_FALSE(read_back.has_value());
  EXPECT_EQ(read_back.error().code, qcore::fonts::errors::kFontsCacheCorrupt);
  EXPECT_EQ(store.entry_count(), 0U);
}
