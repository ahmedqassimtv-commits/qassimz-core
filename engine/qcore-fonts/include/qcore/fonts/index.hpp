// qcore::fonts::index — the published index model and its parser (ORDER 66
// section 2). Pure C++20: the model is the same whether the bytes came from
// a local file, a host-written cache file, or later an HTTP source. Nothing
// here reads the clock or a file's mtime: verification is content hashes
// only, because the bytes may have been downloaded and their timestamps are
// meaningless.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::fonts {

// The schema version this build understands. A higher number is refused,
// never guessed at (ORDER 66 section 2.2).
inline constexpr int kSupportedSchema = 1;

// The licence block a family carries.
struct licence {
  std::string spdx;
  std::string name;
  std::string url;
  std::string file;         // path relative to the index root
  std::string file_sha256;  // lowercase hex, 64 characters
};

// One weight of a family: the numeric weight and the font id that supplies it.
struct weight_slot {
  int weight = 0;
  std::string font_id;
};

// A family as the index declares it. `weights` is kept in weight order for
// display; readers must not depend on the order in the file.
struct family_entry {
  std::string id;
  std::string name;
  std::string name_ar;
  std::string designer;
  std::string languages;
  licence lic;
  std::vector<weight_slot> weights;
};

// One font file. The id is stable forever; a retired entry stays in the
// index with `deprecated` set rather than disappearing.
struct font_entry {
  std::string id;
  std::string family;
  std::string style;
  int weight = 0;
  int width = 100;
  bool italic = false;
  std::string postscript_name;
  std::string format;   // "ttf" or "otf"
  std::string file;     // content addressed, files/<aa>/<sha256>.<ext>
  std::uint64_t bytes = 0;
  std::string sha256;
  std::string font_version;
  std::string added_at;  // ISO date, informational only
  bool deprecated = false;
};

// A family we may not ship, with the reason. It travels in the index so the
// decision does not live in someone's memory (ORDER 66 section 4.3).
struct excluded_entry {
  std::string id;
  std::string name;
  std::string reason;
  std::string evidence;
};

// One parsed, validated index. Immutable once built: refresh() replaces the
// whole snapshot instead of mutating it.
struct index_snapshot {
  // The special members are spelled out because the implicit ones lie about
  // what they can do. A default construction allocates, so it can throw.
  // A move does not: the tables are swapped, and std::string and std::map
  // swap with the default allocator are noexcept, so the move really is
  // noexcept and the analyzer finds no throw path through it (the implicit
  // move it would otherwise generate is traced into the MSVC STL's
  // _Throw_bad_array_new_length, which is why this is written out).
  index_snapshot() noexcept(false) {}
  index_snapshot(const index_snapshot&) = default;
  index_snapshot& operator=(const index_snapshot&) = default;
  index_snapshot(index_snapshot&& other) noexcept : schema(other.schema) { swap_tables(other); }
  index_snapshot& operator=(index_snapshot&& other) noexcept {
    if (this != &other) {
      schema = other.schema;
      swap_tables(other);
    }
    return *this;
  }
  ~index_snapshot() = default;

  int schema = 0;
  std::string library;
  std::string library_version;
  std::string generated_at;
  std::string notice;
  std::map<std::string, family_entry> families;
  std::map<std::string, font_entry> fonts;
  std::map<std::string, excluded_entry> excluded;

 private:
  void swap_tables(index_snapshot& other) noexcept {
    library.swap(other.library);
    library_version.swap(other.library_version);
    generated_at.swap(other.generated_at);
    notice.swap(other.notice);
    families.swap(other.families);
    fonts.swap(other.fonts);
    excluded.swap(other.excluded);
  }

 public:
  // The font ids of one family in weight order, resolved through `weights`.
  [[nodiscard]] std::vector<std::string> fonts_for_family(std::string_view family_id) const;

  // True when `id` names a font that may be used (present and not deprecated).
  [[nodiscard]] bool is_usable(std::string_view id) const;
};

// Parses and validates one index document. Every refusal is a named code:
// kFontsSchemaUnsupported when `schema` is above kSupportedSchema,
// kFontsIndexInvalid with the first failing JSON path in the message for
// anything else, kFontsDuplicateId when two entries claim one id.
//
// The bytes are expected to contain no JSON array anywhere (ORDER 66
// section 2.1); the strict parser enforces that, so an index that needs
// allow_arrays is refused here exactly as qcore-json refuses it.
[[nodiscard]] qcore::result<index_snapshot> parse_index(std::string_view text);

// One page of families for the bridge, because a full library does not fit
// in a 64 KiB message. Families are ordered by id; an empty cursor starts at
// the first. `next_cursor` is empty on the last page. A cursor that does not
// name a known family is kFontsCursorInvalid.
struct family_page {
  std::vector<family_entry> families;
  std::string next_cursor;
  bool has_more = false;
};

inline constexpr std::size_t kDefaultPageSize = 16;

[[nodiscard]] qcore::result<family_page> page_families(const index_snapshot& snapshot,
                                                       std::string_view cursor,
                                                       std::size_t limit = kDefaultPageSize);

}  // namespace qcore::fonts
