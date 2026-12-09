// qcore::plugin::plugin_registry — see registry.hpp (ORDER 65 section 3.3).
#include "qcore/plugin/registry.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "detail/error_util.hpp"
#include "qcore/logging.hpp"
#include "qcore/path_text.hpp"

namespace qcore::plugin {
namespace {

[[nodiscard]] std::string lower_copy(std::string_view text) {
  std::string lowered(text);
  std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                 [](unsigned char value) {
                   return static_cast<char>(std::tolower(value));
                 });
  return lowered;
}

[[nodiscard]] bool has_plugin_extension(std::string_view name) {
  const std::string_view extension = plugin_file_extension();
  if (name.size() < extension.size()) {
    return false;
  }
  return lower_copy(name.substr(name.size() - extension.size())) ==
         lower_copy(extension);
}

}  // namespace

plugin_registry::plugin_registry(logging::logger* logger) : logger_(logger) {}

plugin_registry::~plugin_registry() = default;

void plugin_registry::log_load(const load_record& record) const {
  if (logger_ == nullptr) {
    return;
  }
  const std::string origin = record.builtin ? std::string("built-in") : record.path;
  logger_->log(logging::level::info,
               "plugin registered: id=" + record.id + " from=" + origin,
               "qcore.plugin");
}

void plugin_registry::log_refusal(const std::filesystem::path& path,
                                  const qcore::error& error) const {
  if (logger_ == nullptr) {
    return;
  }
  logger_->log(logging::level::warning,
               "plugin refused: " + qcore::path_to_utf8(path) + ": " +
                   error.message,
               "qcore.plugin");
}

const plugin_registry::entry* plugin_registry::find_entry(
    std::string_view id) const noexcept {
  for (const entry& candidate : entries_) {
    if (candidate.record.id == id) {
      return &candidate;
    }
  }
  return nullptr;
}

const load_record* plugin_registry::find(std::string_view id) const noexcept {
  const entry* const found = find_entry(id);
  return found != nullptr ? &found->record : nullptr;
}

const qcore_plugin_importer_v1* plugin_registry::importer(
    std::string_view id) const noexcept {
  const entry* const found = find_entry(id);
  return found != nullptr ? found->importer : nullptr;
}

const qcore_plugin_effect_v1* plugin_registry::effect(
    std::string_view id) const noexcept {
  const entry* const found = find_entry(id);
  return found != nullptr ? found->effect : nullptr;
}

result<void> plugin_registry::add(load_record record,
                                  const qcore_plugin_importer_v1* importer,
                                  const qcore_plugin_effect_v1* effect,
                                  loaded_plugin module) {
  if (record.id.empty()) {
    return result<void>::err(detail::plugin_error(
        errors::kIdEmpty, "a plugin cannot be registered without an id"));
  }
  const entry* const existing = find_entry(record.id);
  if (existing != nullptr) {
    // A built-in may never be replaced by a file on disk: the collision is a
    // refusal, and the message says which side already holds the id.
    if (existing->record.builtin && !record.builtin) {
      return result<void>::err(detail::plugin_error(
          errors::kIdCollidesWithBuiltin,
          "id " + record.id + " belongs to the built-in " + existing->record.name));
    }
    return result<void>::err(detail::plugin_error(
        errors::kIdDuplicate, "id " + record.id + " is already registered"));
  }

  entry next;
  next.record = std::move(record);
  next.module = std::move(module);
  next.importer = importer;
  next.effect = effect;
  records_.push_back(next.record);
  entries_.push_back(std::move(next));
  log_load(records_.back());
  return result<void>::ok();
}

result<void> plugin_registry::add_builtin(load_record record,
                                          const qcore_plugin_importer_v1* importer,
                                          const qcore_plugin_effect_v1* effect) {
  const std::uint32_t classes = record.class_mask & QCORE_PLUGIN_CLASS_ALL_V1;
  if (classes == 0U) {
    return result<void>::err(detail::plugin_error(
        errors::kNoV1Class, "built-in " + record.id + " names no v1 class"));
  }
  if ((classes & QCORE_PLUGIN_CLASS_IMPORTER) != 0U && importer == nullptr) {
    return result<void>::err(detail::plugin_error(
        errors::kMissingEntryPoint,
        "built-in " + record.id + " names the importer class but has no table"));
  }
  if ((classes & QCORE_PLUGIN_CLASS_VIDEO_EFFECT) != 0U && effect == nullptr) {
    return result<void>::err(detail::plugin_error(
        errors::kMissingEntryPoint,
        "built-in " + record.id + " names the effect class but has no table"));
  }
  record.builtin = true;
  record.class_mask = classes;
  return add(std::move(record), importer, effect, loaded_plugin{});
}

result<void> plugin_registry::discover(const std::filesystem::path& directory) {
  std::error_code exists_error;
  const bool exists = std::filesystem::exists(directory, exists_error);
  if (!exists || exists_error) {
    // A product with no third-party plugins has no plugin directory, and that
    // is an empty scan rather than a failure.
    return result<void>::ok();
  }
  std::error_code status_error;
  if (!std::filesystem::is_directory(directory, status_error) || status_error) {
    // A path that exists but is not a directory is a real refusal: it means the
    // caller passed a plugin file where the directory belongs.
    return result<void>::err(detail::plugin_error(
        errors::kModuleLoadFailed,
        qcore::path_to_utf8(directory) + " is not a plugin directory"));
  }

  std::vector<std::filesystem::path> candidates;
  std::error_code iterate_error;
  for (const auto& item : std::filesystem::directory_iterator(directory, iterate_error)) {
    if (item.is_regular_file(iterate_error) &&
        has_plugin_extension(item.path().filename().string())) {
      candidates.push_back(item.path());
    }
  }
  if (iterate_error) {
    return result<void>::err(detail::plugin_error(
        errors::kModuleLoadFailed,
        "cannot scan " + qcore::path_to_utf8(directory) + ": " +
            iterate_error.message()));
  }

  // Deterministic order: file name, case-insensitive, so two machines holding
  // the same files register them in the same order (ORDER 65 section 3.3).
  std::sort(candidates.begin(), candidates.end(),
            [](const std::filesystem::path& left,
               const std::filesystem::path& right) {
              const std::string left_name = lower_copy(left.filename().string());
              const std::string right_name = lower_copy(right.filename().string());
              if (left_name != right_name) {
                return left_name < right_name;
              }
              return left.filename().string() < right.filename().string();
            });

  for (const std::filesystem::path& path : candidates) {
    load_options options;
    options.logger = logger_;
    auto loaded = load_plugin_file(path, options);
    if (!loaded.has_value()) {
      refusals_.push_back(plugin_refusal{path.string(), loaded.error()});
      continue;
    }
    // Read the record and the class tables out before the plugin is moved into
    // `add`: argument evaluation order is unspecified, and a moved-from
    // loaded_plugin holds an empty record.
    const load_record record = loaded.value().record();
    const qcore_plugin_importer_v1* const importer = loaded.value().importer();
    const qcore_plugin_effect_v1* const effect = loaded.value().effect();
    auto added = add(record, importer, effect, std::move(loaded).take_value());
    if (!added.has_value()) {
      // The loaded_plugin that `add` took by value is destroyed with it, so the
      // module is unloaded before the refusal is recorded.
      refusals_.push_back(plugin_refusal{path.string(), added.error()});
      log_refusal(path, added.error());
    }
  }
  return result<void>::ok();
}

}  // namespace qcore::plugin
