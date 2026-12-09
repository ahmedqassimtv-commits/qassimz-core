// qcore::plugin::plugin_registry — the one table every plugin is registered in
// (ORDER 65 section 3.3, item 5 / Stage F).
//
// Built-ins first, then a deterministic directory scan. A built-in cannot be
// overridden by a file with the same id: the collision is a refusal, and it is
// reported, not silently resolved.
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/plugin/loader.hpp"
#include "qcore/result.hpp"

namespace qcore::logging {
class logger;
}

namespace qcore::plugin {

// One file the scan would not register, with the reason. A refused file never
// stops the scan: one bad plugin in a directory must not hide the good ones.
struct plugin_refusal {
  std::string path;
  qcore::error error;
};

class plugin_registry {
 public:
  // `logger` is optional and outlives the registry.
  explicit plugin_registry(logging::logger* logger = nullptr);
  ~plugin_registry();

  plugin_registry(const plugin_registry&) = delete;
  plugin_registry& operator=(const plugin_registry&) = delete;
  plugin_registry(plugin_registry&&) = delete;
  plugin_registry& operator=(plugin_registry&&) = delete;

  // Registers a plugin the host ships. It goes through the same table and the
  // same id rule as a file; only the record's `builtin` flag differs.
  result<void> add_builtin(load_record record,
                           const qcore_plugin_importer_v1* importer,
                           const qcore_plugin_effect_v1* effect);

  // Scans `directory` for plugin files, sorted by file name, case-insensitive,
  // so two machines with the same files register them in the same order. A
  // missing directory is an empty scan, not a failure: a product with no
  // third-party plugins has no directory.
  result<void> discover(const std::filesystem::path& directory);

  // Registered plugins in load order: built-ins first, then the scan.
  [[nodiscard]] const std::vector<load_record>& records() const noexcept {
    return records_;
  }
  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
  [[nodiscard]] const load_record* find(std::string_view id) const noexcept;
  [[nodiscard]] const qcore_plugin_importer_v1* importer(
      std::string_view id) const noexcept;
  [[nodiscard]] const qcore_plugin_effect_v1* effect(
      std::string_view id) const noexcept;

  // Files the scan refused, in scan order.
  [[nodiscard]] const std::vector<plugin_refusal>& refusals() const noexcept {
    return refusals_;
  }

 private:
  struct entry {
    load_record record;
    loaded_plugin module;  // empty for a built-in
    const qcore_plugin_importer_v1* importer = nullptr;
    const qcore_plugin_effect_v1* effect = nullptr;
  };

  [[nodiscard]] result<void> add(load_record record,
                                 const qcore_plugin_importer_v1* importer,
                                 const qcore_plugin_effect_v1* effect,
                                 loaded_plugin module);
  [[nodiscard]] const entry* find_entry(std::string_view id) const noexcept;
  void log_load(const load_record& record) const;
  void log_refusal(const std::filesystem::path& path,
                   const qcore::error& error) const;

  logging::logger* logger_ = nullptr;
  std::vector<entry> entries_;
  std::vector<load_record> records_;
  std::vector<plugin_refusal> refusals_;
};

}  // namespace qcore::plugin
