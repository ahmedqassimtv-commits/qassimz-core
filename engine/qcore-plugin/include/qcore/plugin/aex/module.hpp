// qcore::plugin::aex — static reader for an Adobe effect module (.aex).
//
// What this header is: our own declarations of only the structures this
// adapter reads from a plugin file, named our way, with a provenance note on
// each. It contains no Adobe header text, no SDK excerpt and no Adobe code
// (ORDER 66 section 8).
//
// What it does NOT do: it does not load the module, and it does not call any
// entry point. Everything here is read from the file's own structures (the PE
// export table, the resource directory, the RT_VERSION resource and the
// localization string table). The declared parameter list of a modern After
// Effects effect is produced by the plugin's metadata entry at run time, not
// stored in the file; see `parameters_from` and `parameters_note`.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qcore/plugin/aex/errors.hpp"
#include "qcore/result.hpp"

namespace qcore::plugin::aex {

// Which dispatch family a module belongs to, decided by which known entry
// point names its export table carries. Observed, not assumed: the three
// fixtures export FilterMain, EffectMainExtra+EffectMainExtra2, and
// EffectMainExtra respectively, and none of them exports EffectMain.
enum class plugin_family : std::uint8_t {
  unknown = 0,
  ae_effect,
  premiere_video_filter,
};

const char* to_string(plugin_family family);

// One exported symbol, as the export table states it.
struct export_entry {
  std::string name;
  std::uint32_t ordinal = 0;
  std::uint32_t rva = 0;
  bool operator==(const export_entry&) const = default;
};

enum class resource_name_kind : std::uint8_t { id, named };

// One leaf of the resource directory: type, name, language, and where the
// bytes are. A PiPL, when a module has one, appears here as type_name "PiPL".
struct resource_entry {
  resource_name_kind type_kind = resource_name_kind::id;
  std::uint32_t type_id = 0;
  std::string type_name;
  resource_name_kind name_kind = resource_name_kind::id;
  std::uint32_t name_id = 0;
  std::string name;
  std::uint32_t language = 0;
  std::uint32_t rva = 0;
  std::uint32_t size = 0;
};

// One property of a PiPL resource: its four-character key and its data size.
struct pipl_property {
  std::string key;
  std::uint32_t size = 0;
  bool operator==(const pipl_property&) const = default;
};

// A PiPL property list, read as far as its envelope. `kind`, `name` and
// `category` are decoded from their properties ('kind' is a four-character
// code; 'name' and 'catg' are length-prefixed strings). The parameter block
// inside a 'parm' property is deliberately NOT decoded: no fixture in hand
// carries a PiPL, so its layout has not been observed, and ORDER 66 section
// 8.2 forbids filling an unobserved layout in from memory.
struct pipl_info {
  std::uint32_t version = 0;
  std::string kind;
  std::string name;
  std::string category;
  std::vector<pipl_property> properties;
};

struct parameter_description {
  // Declared parameter name, as the module declares it.
  std::string name;
  // Declared value type, e.g. "long" or "Clr ". Empty when the source does not
  // declare one.
  std::string type;
};

// One entry of the module's localization table, keyed by its own index.
//
// This is deliberately NOT a parameter list. Measured against the three real
// fixtures, the table holds parameter labels (Add Grain: "Viewing Mode",
// "Size", "Intensity"), but also popup item lists, format strings
// ("%d%% (frame %d%s of %d)"), error messages ("Failed to acquire suite."),
// a single space, and the effect description at index 0. Add Grain's table has
// 62 usable entries for an effect with far fewer parameters, so a host that
// draws this as a parameter list shows junk. It is exposed because it is real
// data the file states, not because it declares anything.
struct parameter_label {
  std::uint32_t table_index = 0;
  std::string text;
};

// One key/value pair from the module's own localization table.
struct localization_string {
  std::string key;
  std::string value;
};

struct module_description {  // NOLINT(bugprone-exception-escape) -- false positive on a plain data struct: its std::string members can allocate, the implicit default constructor is treated as noexcept because the MSVC STL marks those constructors noexcept, so a bad_alloc here would terminate; the pinned 22.1.8 reports exactly that path as it does at result.hpp:48 and on qcore-project's object and property_set (BASE_AUDIT rows 1 and 5, REG-165). Third instance of the same false positive: a fourth is a decision about the check, not another raise of the baseline
  std::string path;
  std::uint64_t size_bytes = 0;
  std::uint16_t machine = 0;
  bool is_64_bit = false;
  bool is_dll = false;

  plugin_family family = plugin_family::unknown;
  // Which export names produced that classification, for the report.
  std::string family_reason;

  std::vector<export_entry> exports;
  // PluginDataEntryFunction or PluginDataEntryFunction2, when exported.
  std::optional<export_entry> metadata_entry;
  // Every export whose name is a known dispatch entry for a known family.
  std::vector<export_entry> dispatch_entries;
  // xGPUFilterEntry, recorded because ORDER 66 defers the GPU path, not used.
  std::vector<export_entry> gpu_entries;

  std::vector<resource_entry> resources;
  std::optional<pipl_info> pipl;

  // From the localization table: $$$/AE/Effect/Name/<x> and
  // $$$/MediaCore/FiltersAndEffects/Category/<x>.
  std::string effect_name;
  std::string effect_category;
  std::vector<localization_string> localization_strings;
  // Distinct strings ending in " Suite": a lower bound on the suites the
  // module can acquire, not the list it asks for on a given command.
  std::vector<std::string> named_suites;

  // Declared parameters. Empty for every fixture in hand: no PiPL carries the
  // declaration, and the declaration a modern effect has is produced by its
  // metadata entry at run time, which this reader does not call. See
  // `parameters_note` for the reason in the file's own terms.
  std::vector<parameter_description> parameters;
  // The module's localization table entries that look like labels, in table
  // order. Not a declaration; see `parameter_label`.
  std::vector<parameter_label> parameter_labels;
  std::string parameters_note;

  // From the RT_VERSION resource: CompanyName, FileVersion, ProductVersion,
  // InternalName, OriginalFilename and friends.
  std::map<std::string, std::string> version_strings;
};

// Read one plugin file from disk. A file that is not a PE image is an error;
// a PE image with no entry point this adapter knows is not an error, it is a
// module with family `unknown` and a reason.
result<module_description> describe_file(const std::string& path);

// The same, over bytes already in memory. `path` is recorded, not opened.
result<module_description> describe_image(std::span<const std::uint8_t> image,
                                          std::string path);

}  // namespace qcore::plugin::aex
