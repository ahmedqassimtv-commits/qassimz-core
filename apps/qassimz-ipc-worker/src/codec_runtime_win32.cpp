#include "codec_runtime.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <windows.h>

#include <libavcodec/version.h>
#include <libavutil/version.h>

#include "qassimz_codec_digests.h"
#include "qassimz_worker_codec_names.hpp"
#include "qcore/error.hpp"
#include "qcore/resource.hpp"
#include "qcore/security/codec_pin.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qassimz::worker {
namespace {

qcore::result<void> load_error(const char* message, DWORD error) {
  return qcore::result<void>::err(qcore::make_error(
      qcore::errors::kIoError, std::string(message) + " (Win32 " +
                                 std::to_string(error) + ")",
      "worker-codecs"));
}

qcore::result<void> codec_error(const std::string& message) {
  return qcore::result<void>::err(
      qcore::make_error(qcore::errors::kUnsupported, message, "worker-codecs"));
}

// REG-267: the pin covers every DLL the packaging step stages, so it is larger
// than the five components that are loaded. Anything above this bound is not a
// codec runtime file and is refused rather than read into memory.
constexpr std::size_t kMaxPinnedCodecBytes = std::size_t{512} * 1024 * 1024;

std::string narrow_ascii(const wchar_t* text) {
  std::string out;
  for (const wchar_t* it = text; it != nullptr && *it != L'\0'; ++it) {
    const auto value = static_cast<std::uint32_t>(*it);
    out.push_back(value < 0x80U ? static_cast<char>(value) : '?');
  }
  return out;
}

std::string lowered(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  });
  return out;
}

// The compiled pin, as the portable policy type. Empty when this build was
// configured without a pin list (development builds; see the CMake wiring).
std::vector<qcore::security::codec_pin_entry> pinned_codec_files() {
  std::vector<qcore::security::codec_pin_entry> entries;
  entries.reserve(detail::kPinnedCodecFiles.size());
  for (const auto& file : detail::kPinnedCodecFiles) {
    entries.push_back(
        qcore::security::codec_pin_entry{narrow_ascii(file.name), file.digest});
  }
  return entries;
}

// Hashes the bytes of an open handle. The handle was opened without
// FILE_SHARE_DELETE, so the file cannot be renamed or replaced while it is
// held: the bytes hashed here are the bytes the loader will map.
qcore::result<qcore::security::sha256_digest> sha256_of_handle(HANDLE file) {
  LARGE_INTEGER size{};
  if (::GetFileSizeEx(file, &size) == 0) {
    return qcore::result<qcore::security::sha256_digest>::err(
        qcore::make_error(qcore::errors::kIoError,
                          "cannot size a packaged codec DLL (Win32 " +
                              std::to_string(::GetLastError()) + ")",
                          "worker-codecs"));
  }
  if (size.QuadPart <= 0 ||
      static_cast<std::uint64_t>(size.QuadPart) > kMaxPinnedCodecBytes) {
    return qcore::result<qcore::security::sha256_digest>::err(qcore::make_error(
        qcore::errors::kUnsupported,
        "packaged codec DLL is empty or larger than the pin will read", "worker-codecs"));
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
  LARGE_INTEGER start{};
  if (::SetFilePointerEx(file, start, nullptr, FILE_BEGIN) == 0) {
    return qcore::result<qcore::security::sha256_digest>::err(
        qcore::make_error(qcore::errors::kIoError,
                          "cannot rewind a packaged codec DLL (Win32 " +
                              std::to_string(::GetLastError()) + ")",
                          "worker-codecs"));
  }
  std::size_t read_total = 0;
  while (read_total < bytes.size()) {
    const DWORD want = static_cast<DWORD>(
        std::min<std::size_t>(bytes.size() - read_total, std::size_t{1024} * 1024));
    DWORD got = 0;
    if (::ReadFile(file, bytes.data() + read_total, want, &got, nullptr) == 0) {
      return qcore::result<qcore::security::sha256_digest>::err(
          qcore::make_error(qcore::errors::kIoError,
                            "cannot read a packaged codec DLL (Win32 " +
                                std::to_string(::GetLastError()) + ")",
                            "worker-codecs"));
    }
    if (got == 0) {
      break;
    }
    read_total += got;
  }
  if (read_total != bytes.size()) {
    return qcore::result<qcore::security::sha256_digest>::err(qcore::make_error(
        qcore::errors::kIoError, "short read on a packaged codec DLL", "worker-codecs"));
  }
  return qcore::security::sha256(bytes);
}

// LGPL 2.1 section 6(b): a replacement has to be interface-compatible with the
// version this build was made with. Only the checks that a loaded module can
// answer are here; the digest and the opt-in are decided before the load.
qcore::security::codec_interface_facts interface_facts(codec_modules modules) {
  qcore::security::codec_interface_facts facts{};
  const auto version_of = [](void* module, const char* name) -> unsigned {
    const auto symbol = ::GetProcAddress(static_cast<HMODULE>(module), name);
    if (symbol == nullptr) {
      return 0U;
    }
    using version_function = unsigned (*)();
    return reinterpret_cast<version_function>(symbol)();
  };
  const unsigned avutil_version = version_of(modules.avutil, "avutil_version");
  const unsigned avcodec_version = version_of(modules.avcodec, "avcodec_version");
  if (avutil_version == 0U || avcodec_version == 0U) {
    facts.version_matches = false;
    facts.detail = "the loaded libraries do not report their version";
    return facts;
  }
  const unsigned util_major = (avutil_version >> 16U) & 0xFFU;
  const unsigned util_minor = (avutil_version >> 8U) & 0xFFU;
  const unsigned codec_major = (avcodec_version >> 16U) & 0xFFU;
  const unsigned codec_minor = (avcodec_version >> 8U) & 0xFFU;
  if (util_major != static_cast<unsigned>(LIBAVUTIL_VERSION_MAJOR) ||
      codec_major != static_cast<unsigned>(LIBAVCODEC_VERSION_MAJOR)) {
    facts.version_matches = false;
    facts.detail = "libavutil major " + std::to_string(util_major) +
                   " and libavcodec major " + std::to_string(codec_major) +
                   ", this build was made with major " +
                   std::to_string(LIBAVUTIL_VERSION_MAJOR) + " and " +
                   std::to_string(LIBAVCODEC_VERSION_MAJOR);
    return facts;
  }
  if (util_minor != static_cast<unsigned>(LIBAVUTIL_VERSION_MINOR) ||
      codec_minor != static_cast<unsigned>(LIBAVCODEC_VERSION_MINOR)) {
    facts.version_matches = false;
    facts.detail = "libavutil minor " + std::to_string(util_minor) +
                   " and libavcodec minor " + std::to_string(codec_minor) +
                   ", this build was made with minor " +
                   std::to_string(LIBAVUTIL_VERSION_MINOR) + " and " +
                   std::to_string(LIBAVCODEC_VERSION_MINOR);
    return facts;
  }
  const auto license_symbol =
      ::GetProcAddress(static_cast<HMODULE>(modules.avutil), "avutil_license");
  if (license_symbol == nullptr) {
    facts.exports_resolve = false;
    facts.detail = "libavutil lacks its license export";
    return facts;
  }
  using string_function = const char* (*)();
  const auto* license = reinterpret_cast<string_function>(license_symbol)();
  if (license == nullptr || !std::string_view(license).starts_with("LGPL")) {
    facts.licence_is_lgpl = false;
    facts.detail = std::string("the replacement reports licence ") +
                   (license == nullptr ? "(none)" : license) +
                   ", this build ships LGPL only";
    return facts;
  }
  struct export_check {
    void* module;
    const char* symbol;
  };
  const export_check required[] = {
      {modules.avcodec, "avcodec_find_decoder"},
      {modules.avcodec, "avcodec_send_packet"},
      {modules.avcodec, "avcodec_receive_frame"},
      {modules.swscale, "sws_getContext"},
      {modules.swresample, "swr_alloc_set_opts2"},
  };
  for (const auto& check : required) {
    if (::GetProcAddress(static_cast<HMODULE>(check.module), check.symbol) == nullptr) {
      facts.exports_resolve = false;
      facts.detail = std::string("the replacement does not export ") + check.symbol;
      return facts;
    }
  }
  return facts;
}

// REG-267: the verdict of the pin check, computed once per worker process. The
// shipped closure is 21 DLLs and hashing all of them is not something to
// repeat on every first-frame request; a file in the worker's own directory
// cannot be replaced by anyone outside the trust boundary REG-264 draws.
struct codec_pin_verdict {
  std::optional<qcore::error> failure;
  std::vector<std::string> replacements;
};

codec_pin_verdict compute_codec_pin_verdict(const std::filesystem::path& directory) {
  codec_pin_verdict verdict{};
  const auto pinned_files = pinned_codec_files();
  if (pinned_files.empty()) {
    std::fprintf(stderr,
                 "qassimz-ipc-worker: codec pin absent: this build cannot "
                 "verify its codec runtime (development build)\n");
    return verdict;
  }
  qcore::security::open_file_options codec_open{};
  codec_open.allow_unverifiable_ancestors = true;
  std::error_code opt_in_error;
  const std::string opt_in_name(qcore::security::kCodecReplacementOptInFile);
  const std::filesystem::path opt_in_path{opt_in_name};
  const bool opt_in = std::filesystem::exists(directory / opt_in_path, opt_in_error);
  for (const auto& entry : pinned_files) {
    auto opened = qcore::security::open_file_no_reparse(directory / entry.name, codec_open);
    if (!opened.has_value()) {
      verdict.failure = qcore::make_error(
          qcore::errors::kIoError,
          "packaged codec file is missing: " + entry.name + " (the pin expects it)",
          "worker-codecs");
      return verdict;
    }
    auto digest = sha256_of_handle(static_cast<HANDLE>(opened.value().native_handle()));
    if (!digest.has_value()) {
      verdict.failure = digest.error();
      return verdict;
    }
    qcore::security::codec_measurement measurement{};
    measurement.digest_matches =
        qcore::security::constant_time_equal(digest.value(), entry.digest);
    measurement.replacement_opt_in = opt_in;
    const auto decision = qcore::security::decide_codec_load(
        entry.name, measurement, qcore::security::codec_interface_facts{});
    if (!decision.load) {
      verdict.failure = qcore::make_error(
          qcore::errors::kUnsupported,
          decision.reason + " (pinned " +
              qcore::security::codec_digest_hex(entry.digest) + ", found " +
              qcore::security::codec_digest_hex(digest.value()) + ")",
          "worker-codecs");
      return verdict;
    }
    if (decision.replacement) {
      verdict.replacements.push_back(entry.name);
    }
  }
  // A component the pin does not name would load unverified.
  for (const auto* name : detail::kWorkerCodecDlls) {
    const std::string component = lowered(narrow_ascii(name));
    const bool named = std::any_of(
        pinned_files.begin(), pinned_files.end(), [&component](const auto& entry) {
          return lowered(entry.name) == component;
        });
    if (!named) {
      verdict.failure = qcore::make_error(
          qcore::errors::kUnsupported,
          "codec pin does not name " + component + ", which this build loads",
          "worker-codecs");
      return verdict;
    }
  }
  return verdict;
}

const codec_pin_verdict& codec_pin_verdict_once(const std::filesystem::path& directory) {
  static const codec_pin_verdict verdict = compute_codec_pin_verdict(directory);
  return verdict;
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
      // path is used as-is and REG-264 records what that costs. REG-267 adds the
      // hash pin, which does not need the path to be verifiable.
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

  // REG-267: the bytes are verified against the compiled pin before any of
  // them is mapped. The verdict is computed once per process.
  const auto& verdict = codec_pin_verdict_once(directory);
  if (verdict.failure.has_value()) {
    return qcore::result<void>::err(*verdict.failure);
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

  const codec_modules loaded{modules[0], modules[1], modules[2], modules[3], modules[4]};
  const auto facts = interface_facts(loaded);
  if (!verdict.replacements.empty() &&
      (!facts.version_matches || !facts.licence_is_lgpl || !facts.exports_resolve)) {
    // A replacement that is not interface-compatible is refused after the
    // load and before the first decode; the scope guard unloads it.
    qcore::security::codec_measurement replaced{};
    replaced.digest_matches = false;
    replaced.replacement_opt_in = true;
    const auto decision =
        qcore::security::decide_codec_load(verdict.replacements.front(), replaced, facts);
    return codec_error(decision.reason);
  }
  for (const auto& name : verdict.replacements) {
    std::fprintf(stderr,
                 "qassimz-ipc-worker: codec replacement accepted: %s (it "
                 "differs from the build pin and passed the interface check)\n",
                 name.c_str());
  }

  using string_function = const char* (*)();
  const auto symbol = ::GetProcAddress(static_cast<HMODULE>(loaded.avutil), "avutil_license");
  if (symbol == nullptr) {
    return load_error("packaged avutil lacks its license export", ::GetLastError());
  }
  const auto license_fn = reinterpret_cast<string_function>(symbol);
  const auto* license = license_fn();
  if (license == nullptr || !std::string_view(license).starts_with("LGPL")) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kUnsupported, "packaged FFmpeg did not report LGPL",
        "worker-codecs"));
  }
  // kWorkerCodecDlls is exactly avutil, swresample, avcodec, avformat,
  // swscale, and every entry above was loaded, path-checked and, when this
  // build carries a pin, hash-checked.
  return callable(loaded);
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

qcore::result<void> print_codec_pin(std::FILE* out) {
  const auto pinned_files = pinned_codec_files();
  if (pinned_files.empty()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kUnsupported,
        "this build carries no codec pin", "worker-codecs"));
  }
  for (const auto& entry : pinned_files) {
    std::fprintf(out, "%s %s\n", entry.name.c_str(),
                 qcore::security::codec_digest_hex(entry.digest).c_str());
  }
  return qcore::result<void>::ok();
}

}  // namespace qassimz::worker
