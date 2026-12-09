// qcore::plugin::load_plugin_file — see loader.hpp for the fixed order of
// operations this file implements (ORDER 65 section 3.3).
#include "qcore/plugin/loader.hpp"

#include <cstddef>
#include <cstring>
#include <cstdint>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "qcore/path_text.hpp"
#include "qcore/logging.hpp"
#include "qcore/security/crypto.hpp"
#include "detail/error_util.hpp"

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace qcore::plugin {
namespace {

// Each entry point is a function that returns a pointer to its table, so the
// host resolves the function and calls it; the table itself is plugin-owned
// static storage that lives as long as the module.
using metadata_entry_fn = const qcore_plugin_metadata_v1* (*)();
using importer_entry_fn = const qcore_plugin_importer_v1* (*)();
using effect_entry_fn = const qcore_plugin_effect_v1* (*)();

// The first two metadata fields are the version handshake, so they must be
// readable before struct_size can be compared against this header's size.
constexpr std::uint32_t kMetadataHandshakeBytes =
    static_cast<std::uint32_t>(sizeof(std::uint32_t) * 2U);

void* open_module(const std::filesystem::path& path) {
#if defined(_WIN32)
  // LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR resolves a plugin's own sibling DLLs
  // inside the plugin's directory; LOAD_LIBRARY_SEARCH_DEFAULT_DIRS keeps the
  // application directory and System32 and drops the process directory and
  // PATH (ORDER 65 section 3.3 step 1).
  return static_cast<void*>(::LoadLibraryExW(
      path.c_str(), nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
#else
  return ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void close_module(void* module) noexcept {
#if defined(_WIN32)
  ::FreeLibrary(static_cast<HMODULE>(module));
#else
  ::dlclose(module);
#endif
}

// A module's entry point comes back as a function pointer, and the standard
// gives no conversion between a function pointer and a data pointer. Both
// platforms hand the symbol back through a data pointer, so the bits are
// copied rather than cast: memcpy between same-size trivially copyable types
// is defined, while the cast is only a Microsoft extension and the pinned
// clang-diagnostic-microsoft-cast rejects it.
template <typename Fn>
Fn module_symbol(void* module, const char* name) noexcept {
#if defined(_WIN32)
  const FARPROC symbol = ::GetProcAddress(static_cast<HMODULE>(module), name);
#else
  void* const symbol = ::dlsym(module, name);
#endif
  static_assert(sizeof(Fn) == sizeof(symbol),
                "a function pointer and a data pointer must be the same size "
                "on this platform");
  Fn fn = nullptr;
  std::memcpy(&fn, &symbol, sizeof(fn));
  return fn;
}

std::string platform_reason() {
#if defined(_WIN32)
  return "LoadLibraryExW failed with error " +
         std::to_string(static_cast<unsigned long>(::GetLastError()));
#else
  const char* const reason = ::dlerror();
  return reason != nullptr ? std::string(reason) : std::string("dlopen failed");
#endif
}

[[nodiscard]] result<std::vector<std::uint8_t>> read_file_bytes(
    const std::filesystem::path& path, std::uint64_t max_bytes) {
  std::error_code size_error;
  const std::uintmax_t size = std::filesystem::file_size(path, size_error);
  if (size_error) {
    return result<std::vector<std::uint8_t>>::err(detail::plugin_error(
        errors::kModuleLoadFailed,
        "cannot size " + qcore::path_to_utf8(path) + ": " + size_error.message()));
  }
  if (size > max_bytes) {
    return result<std::vector<std::uint8_t>>::err(detail::plugin_error(
        errors::kFileTooLarge, qcore::path_to_utf8(path) + " is " +
                                   std::to_string(size) + " bytes, cap is " +
                                   std::to_string(max_bytes)));
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return result<std::vector<std::uint8_t>>::err(detail::plugin_error(
        errors::kModuleLoadFailed,
        "cannot open " + qcore::path_to_utf8(path) + " for reading"));
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  if (!bytes.empty()) {
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!input) {
      return result<std::vector<std::uint8_t>>::err(detail::plugin_error(
          errors::kModuleLoadFailed,
          "short read on " + qcore::path_to_utf8(path)));
    }
  }
  return result<std::vector<std::uint8_t>>::ok(std::move(bytes));
}

[[nodiscard]] std::string hex_digest(const qcore::security::sha256_digest& digest) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string text;
  text.reserve(digest.size() * 2U);
  for (const std::uint8_t byte : digest) {
    text.push_back(kHex[byte >> 4U]);
    text.push_back(kHex[byte & 0x0FU]);
  }
  return text;
}

[[nodiscard]] result<loaded_plugin> refuse(const std::filesystem::path& path,
                                           const load_options& options,
                                           qcore::error error) {
  if (options.logger != nullptr) {
    options.logger->log(logging::level::warning,
                        "plugin refused: " + qcore::path_to_utf8(path) + ": " +
                            error.message,
                        "qcore.plugin");
  }
  return result<loaded_plugin>::err(std::move(error));
}

}  // namespace

std::string_view class_name(plugin_class value) noexcept {
  switch (value) {
    case plugin_class::importer:
      return "importer";
    case plugin_class::video_effect:
      return "video_effect";
  }
  return "unknown";
}

std::string class_mask_text(std::uint32_t mask) {
  std::string text;
  if ((mask & QCORE_PLUGIN_CLASS_IMPORTER) != 0U) {
    text.append(class_name(plugin_class::importer));
  }
  if ((mask & QCORE_PLUGIN_CLASS_VIDEO_EFFECT) != 0U) {
    if (!text.empty()) {
      text.push_back(',');
    }
    text.append(class_name(plugin_class::video_effect));
  }
  return text.empty() ? std::string("none") : text;
}

loaded_plugin::~loaded_plugin() { reset(); }

loaded_plugin::loaded_plugin(loaded_plugin&& other) noexcept
    : module_(other.module_),
      metadata_(other.metadata_),
      importer_(other.importer_),
      effect_(other.effect_),
      record_(std::move(other.record_)) {
  other.module_ = nullptr;
  other.metadata_ = nullptr;
  other.importer_ = nullptr;
  other.effect_ = nullptr;
  other.record_ = load_record{};
}

loaded_plugin& loaded_plugin::operator=(loaded_plugin&& other) noexcept {
  if (this != &other) {
    reset();
    module_ = other.module_;
    metadata_ = other.metadata_;
    importer_ = other.importer_;
    effect_ = other.effect_;
    record_ = std::move(other.record_);
    other.module_ = nullptr;
    other.metadata_ = nullptr;
    other.importer_ = nullptr;
    other.effect_ = nullptr;
    other.record_ = load_record{};
  }
  return *this;
}

void loaded_plugin::reset() noexcept {
  if (module_ != nullptr) {
    close_module(module_);
    module_ = nullptr;
  }
  metadata_ = nullptr;
  importer_ = nullptr;
  effect_ = nullptr;
  record_ = load_record{};
}

std::string_view plugin_file_extension() noexcept {
#if defined(_WIN32)
  return ".qplug.dll";
#else
  return ".qplug.so";
#endif
}

result<loaded_plugin> load_plugin_file(const std::filesystem::path& path,
                                       const load_options& options) {
  auto bytes = read_file_bytes(path, options.max_file_bytes);
  if (!bytes.has_value()) {
    return refuse(path, options, bytes.error());
  }
  const auto digest = qcore::security::sha256(bytes.value());
  if (!digest.has_value()) {
    return refuse(path, options,
                  detail::plugin_error(errors::kModuleLoadFailed,
                                       "cannot hash " + qcore::path_to_utf8(path)));
  }

  void* const module = open_module(path);
  if (module == nullptr) {
    return refuse(path, options,
                  detail::plugin_error(errors::kModuleLoadFailed,
                                       "cannot load " + qcore::path_to_utf8(path) +
                                           ": " + platform_reason()));
  }

  // Ownership of the module passes to `plugin` here, so every refusal below
  // unloads it on return without a second path to keep correct.
  loaded_plugin plugin;
  plugin.module_ = module;

  const auto metadata_entry = module_symbol<metadata_entry_fn>(module, QCORE_PLUGIN_METADATA_ENTRY);
  const qcore_plugin_metadata_v1* const metadata =
      metadata_entry != nullptr ? metadata_entry() : nullptr;
  if (metadata == nullptr) {
    return refuse(path, options,
                  detail::plugin_error(
                      errors::kMissingMetadata,
                      qcore::path_to_utf8(path) +
                          " exports no " QCORE_PLUGIN_METADATA_ENTRY));
  }
  if (metadata->struct_size < kMetadataHandshakeBytes) {
    return refuse(path, options,
                  detail::plugin_error(errors::kMetadataTooSmall,
                                       "struct_size " +
                                           std::to_string(metadata->struct_size) +
                                           " is below the version handshake"));
  }
  if (metadata->struct_size < sizeof(qcore_plugin_metadata_v1)) {
    return refuse(path, options,
                  detail::plugin_error(
                      errors::kMetadataTooSmall,
                      "struct_size " + std::to_string(metadata->struct_size) +
                          " is smaller than v1's " +
                          std::to_string(sizeof(qcore_plugin_metadata_v1))));
  }
  if (metadata->abi_major != QCORE_PLUGIN_ABI_MAJOR) {
    return refuse(path, options,
                  detail::plugin_error(
                      errors::kAbiMajorMismatch,
                      "abi_major " + std::to_string(metadata->abi_major) +
                          " is not " + std::to_string(QCORE_PLUGIN_ABI_MAJOR)));
  }
  if (metadata->id == nullptr || metadata->id[0] == '\0') {
    return refuse(path, options,
                  detail::plugin_error(errors::kIdEmpty,
                                       "metadata id is empty"));
  }

  const std::uint32_t v1_classes =
      metadata->class_mask & QCORE_PLUGIN_CLASS_ALL_V1;
  if (v1_classes == 0U) {
    return refuse(path, options,
                  detail::plugin_error(
                      errors::kNoV1Class,
                      std::string("class_mask ") +
                          std::to_string(metadata->class_mask) +
                          " names no v1 class"));
  }

  if ((v1_classes & QCORE_PLUGIN_CLASS_IMPORTER) != 0U) {
    const auto entry = module_symbol<importer_entry_fn>(module, QCORE_PLUGIN_IMPORT_ENTRY);
    const qcore_plugin_importer_v1* const table =
        entry != nullptr ? entry() : nullptr;
    if (table == nullptr) {
      return refuse(path, options,
                    detail::plugin_error(
                        errors::kMissingEntryPoint,
                        "class mask names the importer class but the file "
                        "exports no " QCORE_PLUGIN_IMPORT_ENTRY));
    }
    if (table->struct_size < sizeof(qcore_plugin_importer_v1)) {
      return refuse(path, options,
                    detail::plugin_error(
                        errors::kEntryTableTooSmall,
                        std::string(QCORE_PLUGIN_IMPORT_ENTRY) + " struct_size " +
                            std::to_string(table->struct_size) + " is smaller than v1's " +
                            std::to_string(sizeof(qcore_plugin_importer_v1))));
    }
    if (table->probe == nullptr || table->open == nullptr ||
        table->read_frame == nullptr || table->close == nullptr) {
      return refuse(path, options,
                    detail::plugin_error(
                        errors::kMissingEntryPoint,
                        std::string(QCORE_PLUGIN_IMPORT_ENTRY) +
                            " has a null function pointer"));
    }
    plugin.importer_ = table;
  }

  if ((v1_classes & QCORE_PLUGIN_CLASS_VIDEO_EFFECT) != 0U) {
    const auto entry = module_symbol<effect_entry_fn>(module, QCORE_PLUGIN_EFFECT_VIDEO_ENTRY);
    const qcore_plugin_effect_v1* const table =
        entry != nullptr ? entry() : nullptr;
    if (table == nullptr) {
      return refuse(path, options,
                    detail::plugin_error(
                        errors::kMissingEntryPoint,
                        "class mask names the video effect class but the file "
                        "exports no " QCORE_PLUGIN_EFFECT_VIDEO_ENTRY));
    }
    if (table->struct_size < sizeof(qcore_plugin_effect_v1)) {
      return refuse(path, options,
                    detail::plugin_error(
                        errors::kEntryTableTooSmall,
                        std::string(QCORE_PLUGIN_EFFECT_VIDEO_ENTRY) +
                            " struct_size " + std::to_string(table->struct_size) +
                            " is smaller than v1's " +
                            std::to_string(sizeof(qcore_plugin_effect_v1))));
    }
    if (table->describe == nullptr || table->render == nullptr) {
      return refuse(path, options,
                    detail::plugin_error(
                        errors::kMissingEntryPoint,
                        std::string(QCORE_PLUGIN_EFFECT_VIDEO_ENTRY) +
                            " has a null function pointer"));
    }
    plugin.effect_ = table;
  }

  plugin.metadata_ = metadata;
  plugin.record_.path = qcore::path_to_utf8(path);
  plugin.record_.file_hash = hex_digest(digest.value());
  plugin.record_.id = metadata->id;
  plugin.record_.name = metadata->name != nullptr ? metadata->name : "";
  plugin.record_.version = metadata->version != nullptr ? metadata->version : "";
  plugin.record_.class_mask = v1_classes;
  plugin.record_.abi_major = metadata->abi_major;
  plugin.record_.abi_minor = metadata->abi_minor;
  plugin.record_.builtin = false;

  if (options.logger != nullptr) {
    options.logger->log(logging::level::info,
                        "plugin loaded: id=" + plugin.record_.id +
                            " version=" + plugin.record_.version +
                            " classes=" + class_mask_text(plugin.record_.class_mask) +
                            " abi=" + std::to_string(plugin.record_.abi_major) + "." +
                            std::to_string(plugin.record_.abi_minor) +
                            " path=" + plugin.record_.path +
                            " sha256=" + plugin.record_.file_hash,
                        "qcore.plugin");
  }
  return result<loaded_plugin>::ok(std::move(plugin));
}

result<void> check_plugin_code(std::int32_t code, std::string_view entry_point) {
  if (code == QCORE_PLUGIN_OK) {
    return result<void>::ok();
  }
  return result<void>::err(detail::plugin_error(
      errors::kPluginRefused,
      std::string(entry_point) + " returned " + std::to_string(code)));
}

}  // namespace qcore::plugin
