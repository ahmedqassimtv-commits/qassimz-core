#include "qcore/plugin/aex/module.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pe_image.hpp"
#include "pipl.hpp"
#include "qcore/error.hpp"
#include "qcore/plugin/aex/errors.hpp"

namespace qcore::plugin::aex {
namespace {

constexpr std::string_view kCategory = "qcore.plugin";
constexpr std::size_t kMinStringRun = 8U;
constexpr std::size_t kMaxStringRun = 4096U;
constexpr std::size_t kMaxLocalizationStrings = 4096U;
constexpr std::size_t kMaxNamedSuites = 256U;
constexpr std::string_view kEffectNamePrefix = "$$$/AE/Effect/Name/";
constexpr std::string_view kCategoryPrefix =
    "$$$/MediaCore/FiltersAndEffects/Category/";
constexpr std::string_view kLocalizedStringMarker = "/LStr/";

// Dispatch entry names, and the family each one implies. Every name here is
// either observed in a fixture in hand or listed by the dossier for the same
// family; nothing is inferred from another product's documentation.
struct dispatch_rule {
  std::string_view name;
  plugin_family family;
};

// FilterMain: observed in AddGrain.aex (a fixture).
// EffectMain: dossier [D03 2], 149 files; no fixture exports it.
// EffectMainExtra / EffectMainExtra2: observed in 3DGlasses.aex and
//   3D Camera Tracker.aex.
// MainEntry and xGPUFilterEntry are deliberately absent: no fixture carries
// them, and xGPUFilterEntry is the GPU path ORDER 66 defers.
constexpr std::array<dispatch_rule, 4> kDispatchRules{{
    {"FilterMain", plugin_family::premiere_video_filter},
    {"EffectMain", plugin_family::ae_effect},
    {"EffectMainExtra", plugin_family::ae_effect},
    {"EffectMainExtra2", plugin_family::ae_effect},
}};

constexpr std::array<std::string_view, 2> kMetadataEntryNames{{
    "PluginDataEntryFunction",
    "PluginDataEntryFunction2",
}};

constexpr std::array<std::string_view, 1> kGpuEntryNames{{"xGPUFilterEntry"}};

bool is_printable(std::uint8_t c) { return c >= 0x20U && c <= 0x7EU; }

bool matches_any(std::string_view name,
                 const std::array<std::string_view, 1>& candidates) {
  for (const std::string_view candidate : candidates) {
    if (name == candidate) {
      return true;
    }
  }
  return false;
}

bool matches_any(std::string_view name,
                 const std::array<std::string_view, 2>& candidates) {
  for (const std::string_view candidate : candidates) {
    if (name == candidate) {
      return true;
    }
  }
  return false;
}

std::string_view strip_prefix(std::string_view text, std::string_view prefix) {
  if (text.size() < prefix.size() || text.substr(0U, prefix.size()) != prefix) {
    return {};
  }
  return text.substr(prefix.size());
}

// The trailing decimal index of a $$$/AE/<effect>/LStr/<index> key, if that is
// the shape of the key.
std::optional<std::uint32_t> lstr_index(std::string_view key) {
  if (key.find(kLocalizedStringMarker) == std::string_view::npos) {
    return std::nullopt;
  }
  const std::size_t slash = key.rfind('/');
  if (slash == std::string_view::npos || slash + 1U >= key.size()) {
    return std::nullopt;
  }
  const std::string_view digits = key.substr(slash + 1U);
  if (digits.size() > 6U) {
    return std::nullopt;
  }
  std::uint32_t value = 0;
  for (const char c : digits) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    value = (value * 10U) + static_cast<std::uint32_t>(c - '0');
  }
  return value;
}

// The module's own localization table, plus the two keys that name the effect
// and its category, and the suite names it mentions. All of it is string data
// in the image; none of it is code.
void scan_strings(std::span<const std::uint8_t> image,
                  module_description& out) {
  std::set<std::string> seen_keys;
  std::set<std::string> suites;
  std::map<std::uint32_t, std::string> labels;
  std::size_t cursor = 0;
  while (cursor < image.size()) {
    if (!is_printable(image[cursor])) {
      ++cursor;
      continue;
    }
    const std::size_t start = cursor;
    while (cursor < image.size() && is_printable(image[cursor])) {
      ++cursor;
    }
    const std::size_t run = cursor - start;
    if (run < kMinStringRun || run > kMaxStringRun) {
      continue;
    }
    const std::string text(image.begin() + static_cast<std::ptrdiff_t>(start),
                           image.begin() + static_cast<std::ptrdiff_t>(cursor));
    // " Suite" is six characters, so the suffix starts at size() - 6 and the
    // text has to be longer than the suffix for the name before it to exist.
    if (text.size() > 6U && text.compare(text.size() - 6U, 6U, " Suite") == 0 &&
        suites.size() < kMaxNamedSuites) {
      suites.insert(text);
    }
    const std::string_view view(text);
    if (!view.starts_with("$$$/")) {
      continue;
    }
    const std::size_t equals = view.find('=');
    if (equals == std::string_view::npos) {
      continue;
    }
    const std::string key(view.substr(0U, equals));
    const std::string value(view.substr(equals + 1U));
    if (out.effect_name.empty()) {
      const std::string_view name = strip_prefix(key, kEffectNamePrefix);
      if (!name.empty()) {
        out.effect_name = value;
      }
    }
    if (out.effect_category.empty()) {
      const std::string_view category = strip_prefix(key, kCategoryPrefix);
      if (!category.empty()) {
        out.effect_category = value;
      }
    }
    const std::optional<std::uint32_t> index = lstr_index(key);
    if (index.has_value() && *index > 0U) {
      // A value with a '|' is a popup item list, not one label.
      if (value.find('|') == std::string::npos) {
        labels[*index] = value;
      }
    }
    if (seen_keys.size() < kMaxLocalizationStrings && seen_keys.insert(key).second) {
      localization_string entry;
      entry.key = key;
      entry.value = value;
      out.localization_strings.push_back(std::move(entry));
    }
  }
  out.named_suites.assign(suites.begin(), suites.end());
  for (const auto& [index, text] : labels) {
    parameter_label label;
    label.table_index = index;
    label.text = text;
    out.parameter_labels.push_back(std::move(label));
  }
}

std::string describe_exports(const std::vector<export_entry>& exports) {
  std::string out;
  for (const export_entry& entry : exports) {
    if (!out.empty()) {
      out += ", ";
    }
    out += entry.name;
  }
  return out;
}

void classify(module_description& out) {
  std::set<plugin_family> families;
  std::vector<std::string> names;
  for (const export_entry& entry : out.exports) {
    if (matches_any(entry.name, kMetadataEntryNames)) {
      out.metadata_entry = entry;
      continue;
    }
    if (matches_any(entry.name, kGpuEntryNames)) {
      out.gpu_entries.push_back(entry);
      continue;
    }
    for (const dispatch_rule& rule : kDispatchRules) {
      if (entry.name == rule.name) {
        out.dispatch_entries.push_back(entry);
        families.insert(rule.family);
        names.push_back(entry.name);
        break;
      }
    }
  }
  if (families.size() == 1U) {
    out.family = *families.begin();
    out.family_reason = "exports " + describe_exports(out.dispatch_entries);
    return;
  }
  out.family = plugin_family::unknown;
  if (families.size() > 1U) {
    out.family_reason =
        "exports dispatch entries of more than one family: " +
        describe_exports(out.dispatch_entries);
    return;
  }
  out.family_reason = "no known dispatch entry among " +
                      std::to_string(out.exports.size()) + " exports (" +
                      describe_exports(out.exports) + ")";
}

void attach_pipl(const detail::pe_image& image, module_description& out) {
  for (const resource_entry& entry : out.resources) {
    if (entry.type_kind != resource_name_kind::named ||
        entry.type_name != "PiPL") {
      continue;
    }
    result<std::vector<std::uint8_t>> bytes = image.resource_bytes(entry);
    if (!bytes.has_value()) {
      out.parameters_note = "the PiPL resource could not be read: " +
                            bytes.error().message;
      return;
    }
    result<pipl_info> pipl = detail::parse_pipl(bytes.value());
    if (!pipl.has_value()) {
      out.parameters_note = "the PiPL resource does not parse: " +
                            pipl.error().message;
      return;
    }
    out.pipl = std::move(pipl).take_value();
    return;
  }
}

void decide_parameters(module_description& out) {
  // attach_pipl has already explained a PiPL it could not read; keep that
  // message rather than replacing it with the generic one below.
  if (!out.parameters_note.empty()) {
    return;
  }
  if (out.pipl.has_value()) {
    out.parameters_note =
        "the module carries a PiPL, but its 'parm' block is not decoded by "
        "this reader; no fixture in hand carries a PiPL to observe the layout "
        "against";
    return;
  }
  out.parameters_note =
      "the file states no parameter declaration this reader can read. The "
      "declared list (count, types, flags, defaults) is produced by the "
      "module's metadata entry at run time (PluginDataEntryFunction), which "
      "this reader does not call. The localization table in "
      "`parameter_labels` is display strings, not a declaration.";
}

}  // namespace

const char* to_string(plugin_family family) {
  switch (family) {
    case plugin_family::ae_effect:
      return "ae_effect";
    case plugin_family::premiere_video_filter:
      return "premiere_video_filter";
    case plugin_family::unknown:
      break;
  }
  return "unknown";
}

result<module_description> describe_image(std::span<const std::uint8_t> image,
                                          std::string path) {
  result<detail::pe_image> parsed = detail::pe_image::parse(image);
  if (!parsed.has_value()) {
    return result<module_description>::err(parsed.error());
  }
  const detail::pe_image& pe = parsed.value();
  module_description out;
  out.path = std::move(path);
  out.size_bytes = static_cast<std::uint64_t>(pe.size());
  out.machine = pe.machine();
  out.is_64_bit = pe.is_64_bit();
  out.is_dll = pe.is_dll();

  result<std::vector<export_entry>> exports = pe.read_exports();
  if (!exports.has_value()) {
    return result<module_description>::err(exports.error());
  }
  out.exports = std::move(exports).take_value();
  classify(out);

  result<std::vector<resource_entry>> resources = pe.read_resources();
  if (!resources.has_value()) {
    return result<module_description>::err(resources.error());
  }
  out.resources = std::move(resources).take_value();
  attach_pipl(pe, out);

  result<std::map<std::string, std::string>> version = pe.read_version_strings();
  if (version.has_value()) {
    out.version_strings = std::move(version).take_value();
  }
  scan_strings(image, out);
  decide_parameters(out);
  return result<module_description>::ok(std::move(out));
}

result<module_description> describe_file(const std::string& path) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return result<module_description>::err(make_error(
        errors::kPluginFileUnreadable, "cannot open " + path,
        std::string(kCategory)));
  }
  const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)),
                                        std::istreambuf_iterator<char>());
  if (bytes.empty()) {
    return result<module_description>::err(make_error(
        errors::kPluginFileUnreadable, "file is empty: " + path,
        std::string(kCategory)));
  }
  return describe_image(bytes, path);
}

}  // namespace qcore::plugin::aex
