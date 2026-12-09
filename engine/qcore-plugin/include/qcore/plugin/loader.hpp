// qcore::plugin::load_plugin_file — resolve one plugin file (ORDER 65 section
// 3.3, item 5 / Stage F).
//
// The order of operations is the ABI's defence, and it is fixed:
//   1. load the module with the plugin's own directory first on the search path
//      and never the process directory or PATH;
//   2. resolve the metadata export first and refuse the file if it is missing,
//      without looking up any other export;
//   3. read struct_size and abi_major and refuse a v1 mismatch, an empty id;
//   4. only then resolve the class entry points the class mask names;
//   5. return a record naming the path, the file hash, the id, the version, the
//      classes and the ABI, which the caller logs.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/plugin/api.h"
#include "qcore/plugin/errors.hpp"
#include "qcore/result.hpp"

namespace qcore::logging {
class logger;
}

namespace qcore::plugin {

// The two classes v1 hosts (ORDER 65 section 3.2).
enum class plugin_class : std::uint8_t {
  importer = QCORE_PLUGIN_CLASS_IMPORTER,
  video_effect = QCORE_PLUGIN_CLASS_VIDEO_EFFECT,
};

// "importer", "video_effect", or "unknown" for a bit no class claims.
[[nodiscard]] std::string_view class_name(plugin_class value) noexcept;

// The class mask as text, for the load log: "importer", "video_effect",
// "importer,video_effect", or "none" for an empty mask.
[[nodiscard]] std::string class_mask_text(std::uint32_t mask);

// One plugin's identity as the host recorded it. A built-in has no path and no
// file hash; everything else is filled for a loaded file.
struct load_record {
  std::string path;
  std::string file_hash;
  std::string id;
  std::string name;
  std::string version;
  std::uint32_t class_mask = 0;
  std::uint32_t abi_major = 0;
  std::uint32_t abi_minor = 0;
  bool builtin = false;
};

struct load_options {
  // Optional. When set, every load attempt writes one line: a load at info, a
  // refusal at warning (ORDER 65 section 3.3 step 5).
  logging::logger* logger = nullptr;
  // Largest file the loader will read to hash it. A plugin is a small DLL; the
  // cap exists so a mistaken path cannot pull a multi-gigabyte file into
  // memory.
  std::uint64_t max_file_bytes = 64ULL * 1024ULL * 1024ULL;
};

// A loaded plugin file: the module handle plus the metadata and class tables it
// resolved. Move-only, and unloads the module when it goes out of scope, so a
// plugin that fails a later step cannot stay loaded.
class loaded_plugin {
 public:
  loaded_plugin() = default;
  ~loaded_plugin();

  loaded_plugin(const loaded_plugin&) = delete;
  loaded_plugin& operator=(const loaded_plugin&) = delete;
  loaded_plugin(loaded_plugin&& other) noexcept;
  loaded_plugin& operator=(loaded_plugin&& other) noexcept;

  [[nodiscard]] bool valid() const noexcept { return module_ != nullptr; }
  [[nodiscard]] const load_record& record() const noexcept { return record_; }
  [[nodiscard]] const qcore_plugin_metadata_v1* metadata() const noexcept {
    return metadata_;
  }
  // Non-null only when the class mask names the importer class.
  [[nodiscard]] const qcore_plugin_importer_v1* importer() const noexcept {
    return importer_;
  }
  // Non-null only when the class mask names the video effect class.
  [[nodiscard]] const qcore_plugin_effect_v1* effect() const noexcept {
    return effect_;
  }

  // Unloads the module and clears the record. Idempotent.
  void reset() noexcept;

 private:
  friend result<loaded_plugin> load_plugin_file(const std::filesystem::path& path,
                                                const load_options& options);
  void* module_ = nullptr;
  const qcore_plugin_metadata_v1* metadata_ = nullptr;
  const qcore_plugin_importer_v1* importer_ = nullptr;
  const qcore_plugin_effect_v1* effect_ = nullptr;
  load_record record_{};
};

// Resolves one file. On success the record carries the file's SHA-256 as
// lower-case hex. On refusal the returned error carries this module's category
// and one of the codes in errors.hpp, and the module is already unloaded.
[[nodiscard]] result<loaded_plugin> load_plugin_file(
    const std::filesystem::path& path, const load_options& options = {});

// The file-name pattern a plugin directory scan matches: ".qplug.dll" on
// Windows, and ".qplug.so" elsewhere. The suffix follows the platform's own
// module naming so the same rule names the same artifact on every host; the
// order states the Windows spelling because Windows is the shipping platform.
[[nodiscard]] std::string_view plugin_file_extension() noexcept;

// Maps a plugin's int32_t return code to this module's error. Zero is success;
// a negative code is a refusal carrying errors::kPluginRefused and a message
// naming the entry point and the code the plugin returned, so the host has one
// place that turns a plugin's own refusal into a qcore error (ORDER 65 section
// 3.6 mitigation 3).
[[nodiscard]] result<void> check_plugin_code(std::int32_t code,
                                            std::string_view entry_point);

}  // namespace qcore::plugin
