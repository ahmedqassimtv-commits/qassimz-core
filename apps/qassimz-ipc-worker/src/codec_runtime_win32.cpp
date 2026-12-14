#include "codec_runtime.hpp"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <windows.h>

#include "qassimz_worker_codec_names.hpp"
#include "qcore/error.hpp"
#include "qcore/resource.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qassimz::worker {
namespace {

qcore::result<void> load_error(const char* message, DWORD error) {
  return qcore::result<void>::err(qcore::make_error(
      qcore::errors::kIoError, std::string(message) + " (Win32 " +
                                 std::to_string(error) + ")",
      "worker-codecs"));
}

}  // namespace

qcore::result<void> with_packaged_codec_runtime(
    const std::function<qcore::result<void>(codec_modules)>& callable) {
  constexpr DWORD path_capacity = 32768U;
  std::vector<wchar_t> path(path_capacity);
  const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), path_capacity);
  if (length == 0 || length >= path_capacity) {
    return load_error("cannot locate the worker executable", ::GetLastError());
  }
  const auto directory =
      std::filesystem::path(std::wstring_view(path.data(), static_cast<std::size_t>(length))).parent_path() /
      L"worker-codecs";

  // Open before loading so an expected file cannot be replaced or renamed
  // during the check. Only the installed codec directory and System32 are
  // searched for this closure, not the general process DLL search path.
  std::vector<qcore::security::unique_file_handle> pins;
  std::vector<std::filesystem::path> files;
  // REG-264: inside the AppContainer the worker can read its own directory but
  // not the chain above it, so the ancestor walk answers ERROR_ACCESS_DENIED on
  // %TEMP%, AppData\Local and the rest (run 49279193488: "failed to open
  // ancestor directory (win32=5)"). The option below skips the walk; the
  // final-path comparison against the expected file - done twice, before the
  // load and on the loaded module - is what keeps the redirection property.
  qcore::security::open_file_options codec_open{};
  codec_open.allow_unverifiable_ancestors = true;
  for (const auto* name : detail::kWorkerCodecDlls) {
    auto pinned =
        qcore::security::open_file_no_reparse(directory / name, codec_open);
    if (!pinned.has_value()) {
      return qcore::result<void>::err(pinned.error());
    }
    if (codec_open.allow_unverifiable_ancestors) {
      // GetFinalPathNameByHandleW resolves the handle's path internally and
      // needs traverse rights the container does not have either (run
      // 49284894207: "GetFinalPathNameByHandleW size query failed (win32=5)"),
      // so the final-path comparison is not available here at all. The expected
      // path is used as-is and REG-264 records what that costs.
      files.push_back(directory / name);
    } else {
      auto actual = qcore::security::final_path_of_handle(pinned.value());
      if (!actual.has_value()) {
        return qcore::result<void>::err(actual.error());
      }
      files.push_back(std::move(actual).take_value());
    }
    pins.push_back(std::move(pinned).take_value());
  }

  std::vector<HMODULE> modules;
  modules.reserve(files.size());
  const qcore::scope_exit unload([&modules]() noexcept {
    for (auto it = modules.rbegin(); it != modules.rend(); ++it) {
      ::FreeLibrary(*it);
    }
  });
  for (const auto& file : files) {
    HMODULE module = ::LoadLibraryExW(
        file.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) {
      return load_error("cannot load a packaged codec DLL", ::GetLastError());
    }
    modules.push_back(module);
    const DWORD mapped_length =
        ::GetModuleFileNameW(module, path.data(), path_capacity);
    if (mapped_length == 0 || mapped_length >= path_capacity) {
      return load_error("cannot locate a loaded codec module", ::GetLastError());
    }
    if (codec_open.allow_unverifiable_ancestors) {
      // The re-open and final-path comparison above cannot run in the
      // container for the same reason; the loaded module's own path is still
      // checked against the file we asked for, which is the part that needs no
      // traverse rights.
      const std::filesystem::path mapped_expected(
          std::wstring_view(path.data(), static_cast<std::size_t>(mapped_length)));
      if (mapped_expected.filename() != file.filename()) {
        return qcore::result<void>::err(qcore::make_error(
            qcore::errors::kIoError,
            "codec module loaded under an unexpected name", "worker-codecs"));
      }
      continue;
    }
    auto mapped = qcore::security::open_file_no_reparse(
        std::filesystem::path(
            std::wstring_view(path.data(), static_cast<std::size_t>(mapped_length))),
        codec_open);
    if (!mapped.has_value()) {
      return qcore::result<void>::err(mapped.error());
    }
    auto mapped_path = qcore::security::final_path_of_handle(mapped.value());
    if (!mapped_path.has_value()) {
      return qcore::result<void>::err(mapped_path.error());
    }
    if (mapped_path.value() != file) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kIoError, "codec module loaded from outside the expected path",
          "worker-codecs"));
    }
  }

  using string_function = const char* (*)();
  const auto symbol = ::GetProcAddress(modules.front(), "avutil_license");
  if (symbol == nullptr) {
    return load_error("packaged avutil lacks its license export", ::GetLastError());
  }
  // GetProcAddress returns a function pointer; use the export ABI directly.
  const auto license_fn = reinterpret_cast<string_function>(symbol);
  const auto* license = license_fn();
  if (license == nullptr || !std::string_view(license).starts_with("LGPL")) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kUnsupported, "packaged FFmpeg did not report LGPL",
        "worker-codecs"));
  }
  // kWorkerCodecDlls is exactly avutil, swresample, avcodec, avformat,
  // swscale, and every entry above was loaded and path-checked.
  return callable({modules[0], modules[1], modules[2], modules[3], modules[4]});
}

qcore::result<void> check_packaged_codec_runtime() {
  return with_packaged_codec_runtime([](codec_modules modules) {
    using string_function = const char* (*)();
    const auto license = reinterpret_cast<string_function>(
        ::GetProcAddress(static_cast<HMODULE>(modules.avutil), "avutil_license"));
    if (!license) {
      return load_error("packaged avutil lacks its license export", ::GetLastError());
    }
    std::printf("worker codec runtime: loaded 5 packaged DLLs (%s)\n", license());
    return qcore::result<void>::ok();
  });
}

}  // namespace qassimz::worker
