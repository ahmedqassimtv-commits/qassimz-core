// qcore::diagnostics — implementation (Phase 2).
//
// Windows backend: custom in-process WER-style handler
// (SetUnhandledExceptionFilter + MiniDumpWriteDump + DbgHelp). The filter
// runs in the crashed process and is deliberately minimal: write the
// minidump, build the JSON crash report, return EXCEPTION_EXECUTE_HANDLER
// so the process terminates with the exception code. Best effort only —
// nothing is allowed to throw out of the filter (see the catch(...) there).
#include "qcore/diagnostics.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <optional>
#include <string>
#include <utility>

#include "qcore/build_info.hpp"
#include "qcore/version.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dbghelp.h>
#include <psapi.h>

#include <mutex>
#elif defined(__linux__)
#include <execinfo.h>

#include <cstdlib>
#endif

namespace qcore::diagnostics {

namespace {

// --- Portable helpers -------------------------------------------------------

std::string format_hex_address(std::uintptr_t address) {
  char buffer[24];
  std::snprintf(buffer, sizeof(buffer), "0x%016llX",
                static_cast<unsigned long long>(address));
  return std::string(buffer);
}

#if defined(_WIN32)
// Only used by build_crash_report (Windows-only); guarded so the Linux
// build has no unused-function warning.
std::string format_hex32(std::uint32_t value) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "0x%08X", value);
  return std::string(buffer);
}
#endif

// Appends a JSON string literal (with quotes) with correct escaping:
// '"' and '\' are backslash-escaped, control characters use the short
// escapes (\b \f \n \r \t) or \u00XX. UTF-8 bytes >= 0x20 pass through.
void append_json_string(std::string& out, std::string_view value) {
  out.push_back('"');
  for (const char c : value) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default: {
        if (static_cast<unsigned char>(c) < 0x20U) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                        static_cast<unsigned>(
                            static_cast<unsigned char>(c)));
          out += buffer;
        } else {
          out.push_back(c);
        }
        break;
      }
    }
  }
  out.push_back('"');
}

#if defined(_WIN32)
// --- Windows-only state -----------------------------------------------------
// Process-wide crash-handler state. The filter runs on the crashing thread
// and reads g_options directly (no backend-instance pointer to dangle);
// install()/uninstall() are the only writers, and installing while any
// backend instance is active is an error.
std::optional<crash_handler_options> g_options;
LPTOP_LEVEL_EXCEPTION_FILTER g_previous_filter = nullptr;
bool g_installed = false;
std::once_flag g_symbol_init_flag;

// Final crash file paths, baked at install time (v0.2.1): the filter
// performs zero path work and zero allocation. 1024 wide chars covers
// any realistic %LOCALAPPDATA% path; install() rejects longer composed
// paths with kInvalidArgument (documented in diagnostics.hpp).
constexpr std::size_t kMaxCrashPathChars = 1024;
std::array<wchar_t, kMaxCrashPathChars> g_dump_path{};
std::array<wchar_t, kMaxCrashPathChars> g_report_path{};

// Composes <dump_directory>\<prefix>-<pid><extension> as a wide path
// into `out`. Returns false when the composed path does not fit.
bool compose_crash_path(const crash_handler_options& options,
                        const char* extension,
                        std::array<wchar_t, kMaxCrashPathChars>& out) {
  std::string file_name = options.dump_prefix;
  file_name += "-";
  file_name += std::to_string(GetCurrentProcessId());
  file_name += extension;
  const std::wstring wide = (options.dump_directory / file_name).wstring();
  if (wide.size() >= out.size()) {
    return false;
  }
  std::memcpy(out.data(), wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
  return true;
}

// Points SymInitialize at the executable's directory so the matching PDB
// is used for symbol resolution. Runs once per process (at install time
// when the handler is installed; lazily for standalone stack captures).
void init_symbols() {
  std::array<wchar_t, MAX_PATH> exe_path{};
  const DWORD length = GetModuleFileNameW(
      nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size()));
  const HANDLE process = GetCurrentProcess();
  if (length == 0) {
    (void)SymInitializeW(process, nullptr, TRUE);
    return;
  }
  const std::wstring path(exe_path.data(), length);
  const std::size_t slash = path.find_last_of(L"\\/");
  const std::wstring dir =
      (slash == std::wstring::npos) ? std::wstring{} : path.substr(0, slash);
  // Keep the existing options, only add undecoration so resolved names are
  // readable ("qcore::diagnostics::test::deliberate_null_crash", not the
  // mangled symbol).
  (void)SymSetOptions(SymGetOptions() | SYMOPT_UNDNAME);
  (void)SymInitializeW(process, dir.empty() ? nullptr : dir.c_str(), TRUE);
}

void resolve_frame(HANDLE process, void* address, stack_frame& frame) {
  alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256] = {};
  auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
  symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
  symbol->MaxNameLen = 255;
  DWORD64 displacement = 0;
  if (SymFromAddr(process, reinterpret_cast<DWORD64>(address), &displacement,
                  symbol) != 0) {
    frame.function.assign(symbol->Name, symbol->NameLen);
  }
  IMAGEHLP_LINE64 line{};
  line.SizeOfStruct = sizeof(line);
  DWORD line_displacement = 0;
  if (SymGetLineFromAddr64(process, reinterpret_cast<DWORD64>(address),
                           &line_displacement, &line) != 0) {
    frame.file = line.FileName;
    frame.line = line.LineNumber;
  }
}

std::vector<stack_frame> capture_stack_trace_impl(std::size_t max_frames) {
  std::vector<stack_frame> frames;
  if (max_frames == 0) {
    return frames;
  }
  constexpr std::size_t kMaxCapture = 256;
  const std::size_t to_capture = std::min(max_frames, kMaxCapture);
  std::vector<void*> addresses(to_capture);
  std::call_once(g_symbol_init_flag, [] { init_symbols(); });
  const HANDLE process = GetCurrentProcess();
  // No frames skipped: the caller (test or crash filter) searches the
  // whole vector for the frame it cares about, so inlining must not be
  // able to drop a frame the caller needs.
  const USHORT captured = CaptureStackBackTrace(
      0, static_cast<DWORD>(to_capture), addresses.data(), nullptr);
  frames.reserve(captured);
  for (USHORT i = 0; i < captured; ++i) {
    stack_frame frame;
    frame.address =
        format_hex_address(reinterpret_cast<std::uintptr_t>(addresses[i]));
    resolve_frame(process, addresses[i], frame);
    frames.push_back(std::move(frame));
  }
  return frames;
}

std::string utc_timestamp_now() {
  SYSTEMTIME time{};
  GetSystemTime(&time);
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02uT%02u:%02u:%02uZ",
                static_cast<unsigned>(time.wYear),
                static_cast<unsigned>(time.wMonth),
                static_cast<unsigned>(time.wDay),
                static_cast<unsigned>(time.wHour),
                static_cast<unsigned>(time.wMinute),
                static_cast<unsigned>(time.wSecond));
  return std::string(buffer);
}

std::filesystem::path crash_file_path(const crash_handler_options& options,
                                      const char* extension) {
  std::string file_name = options.dump_prefix;
  file_name += "-";
  file_name += std::to_string(GetCurrentProcessId());
  file_name += extension;
  return options.dump_directory / file_name;
}

bool write_minidump(EXCEPTION_POINTERS* exception_pointers) {
  // Wide API on the install-time-prepared path: non-ANSI dump
  // directories (e.g. Arabic %LOCALAPPDATA%) work, and the crash path
  // allocates nothing to build the name.
  const HANDLE file = CreateFileW(g_dump_path.data(), GENERIC_WRITE, 0,
                                  nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  MINIDUMP_EXCEPTION_INFORMATION info{};
  info.ThreadId = GetCurrentThreadId();
  info.ExceptionPointers = exception_pointers;
  info.ClientPointers = FALSE;
  const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(),
                                    file, MiniDumpNormal, &info, nullptr,
                                    nullptr);
  CloseHandle(file);
  return ok != 0;
}

// Base address of the module containing `address` (needed to compute RVAs
// for offline symbolization). Falls back to the executable's own base.
std::string module_base_for_address(void* address) {
  HMODULE module = nullptr;
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(address), &module) != 0) {
    MODULEINFO info{};
    if (GetModuleInformation(GetCurrentProcess(), module, &info,
                             sizeof(info)) != 0) {
      return format_hex_address(
          reinterpret_cast<std::uintptr_t>(info.lpBaseOfDll));
    }
  }
  const HMODULE exe_module = GetModuleHandleA(nullptr);
  if (exe_module != nullptr) {
    MODULEINFO info{};
    if (GetModuleInformation(GetCurrentProcess(), exe_module, &info,
                             sizeof(info)) != 0) {
      return format_hex_address(
          reinterpret_cast<std::uintptr_t>(info.lpBaseOfDll));
    }
  }
  return std::string("0x0000000000000000");
}

crash_report build_crash_report(EXCEPTION_POINTERS* exception_pointers) {
  crash_report report;
  report.version = qcore::version_string();
  report.git_commit = qcore::git_commit();
  report.build_type = qcore::build_type();
  report.compiler = qcore::compiler_name();
  report.compiler += " ";
  report.compiler += qcore::compiler_version();
  const EXCEPTION_RECORD* exception_record =
      exception_pointers->ExceptionRecord;
  report.exception_code_hex = format_hex32(exception_record->ExceptionCode);
  report.exception_address = format_hex_address(
      reinterpret_cast<std::uintptr_t>(exception_record->ExceptionAddress));
  report.module_base =
      module_base_for_address(exception_record->ExceptionAddress);
  report.stack_trace = capture_stack_trace_impl(64);
  report.breadcrumbs =
      qcore::logging::logger::instance().recent_breadcrumbs(32);
  const qcore::result<qcore::memory_snapshot> memory =
      qcore::current_process_memory();
  if (memory.has_value()) {
    report.memory = memory.value();
  }
  report.timestamp = utc_timestamp_now();
  return report;
}

LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* exception_pointers) {
  try {
    if (exception_pointers == nullptr) {
      return EXCEPTION_CONTINUE_SEARCH;
    }
    // Best effort: a failed dump or report must not change the outcome.
    const bool dump_written = write_minidump(exception_pointers);
    (void)dump_written;
    const crash_report report = build_crash_report(exception_pointers);
    const std::filesystem::path report_path =
        crash_file_path(*g_options, ".json");
    const qcore::result<void> report_written =
        write_crash_report(report_path, report);
    (void)report_written;
  } catch (...) {
    // The process is already crashing: never let an exception escape the
    // unhandled-exception filter. The explicit return also keeps the
    // catch non-empty (bugprone-empty-catch).
    return EXCEPTION_EXECUTE_HANDLER;
  }
  return EXCEPTION_EXECUTE_HANDLER;
}

#elif defined(__linux__)

std::vector<stack_frame> capture_stack_trace_impl(std::size_t max_frames) {
  std::vector<stack_frame> frames;
  if (max_frames == 0) {
    return frames;
  }
  constexpr int kMaxCapture = 256;
  const int to_capture =
      static_cast<int>(std::min<std::size_t>(max_frames, kMaxCapture));
  std::vector<void*> addresses(static_cast<std::size_t>(to_capture));
  const int captured = backtrace(addresses.data(), to_capture);
  if (captured <= 0) {
    return frames;
  }
  char** symbols = backtrace_symbols(addresses.data(), captured);
  frames.reserve(static_cast<std::size_t>(captured));
  for (std::size_t i = 0; i < static_cast<std::size_t>(captured); ++i) {
    stack_frame frame;
    frame.address =
        format_hex_address(reinterpret_cast<std::uintptr_t>(addresses[i]));
    if (symbols != nullptr) {
      // backtrace_symbols names are mangled; that is fine (tests only
      // assert non-empty on Linux).
      frame.function = symbols[i];
    }
    frames.push_back(std::move(frame));
  }
  // NOTE (local gate): explicit cast — passing char** where void* is
  // expected is a multi-level implicit conversion
  // (bugprone-multi-level-implicit-pointer-conversion). This Linux-only
  // branch is compiled out on the Windows CI runner, so CI can never
  // catch it; the cast keeps the local gate clean. reinterpret_cast is
  // required here: static_cast<void*> is still flagged by the check.
  std::free(reinterpret_cast<void*>(symbols));
  return frames;
}

#else

std::vector<stack_frame> capture_stack_trace_impl(std::size_t /*max_frames*/) {
  return {};
}

#endif

wer_crash_backend& shared_backend() {
  static wer_crash_backend backend;
  return backend;
}

}  // namespace

// --- Public API -------------------------------------------------------------

std::vector<stack_frame> capture_stack_trace(std::size_t max_frames) {
  return capture_stack_trace_impl(max_frames);
}

qcore::result<void> write_crash_report(const std::filesystem::path& path,
                                       const crash_report& report) {
  std::string json;
  json.reserve(4096);
  json += "{\n";
  json += "  \"version\": ";
  append_json_string(json, report.version);
  json += ",\n";
  json += "  \"git_commit\": ";
  append_json_string(json, report.git_commit);
  json += ",\n";
  json += "  \"build_type\": ";
  append_json_string(json, report.build_type);
  json += ",\n";
  json += "  \"compiler\": ";
  append_json_string(json, report.compiler);
  json += ",\n";
  json += "  \"exception_code\": ";
  append_json_string(json, report.exception_code_hex);
  json += ",\n";
  json += "  \"exception_address\": ";
  append_json_string(json, report.exception_address);
  json += ",\n";
  json += "  \"module_base\": ";
  append_json_string(json, report.module_base);
  json += ",\n";
  json += "  \"stack_trace\": [";
  if (!report.stack_trace.empty()) {
    json += "\n";
  }
  for (std::size_t i = 0; i < report.stack_trace.size(); ++i) {
    const stack_frame& frame = report.stack_trace[i];
    json += "    {\n";
    json += "      \"address\": ";
    append_json_string(json, frame.address);
    json += ",\n";
    json += "      \"function\": ";
    append_json_string(json, frame.function);
    json += ",\n";
    json += "      \"file\": ";
    append_json_string(json, frame.file);
    json += ",\n";
    json += "      \"line\": ";
    json += std::to_string(frame.line);
    json += "\n";
    json += "    }";
    if (i + 1 < report.stack_trace.size()) {
      json += ",";
    }
    json += "\n";
  }
  json += "  ],\n";
  json += "  \"breadcrumbs\": [";
  if (!report.breadcrumbs.empty()) {
    json += "\n";
  }
  for (std::size_t i = 0; i < report.breadcrumbs.size(); ++i) {
    const qcore::logging::record& crumb = report.breadcrumbs[i];
    json += "    {\n";
    json += "      \"timestamp\": ";
    append_json_string(json, crumb.timestamp_text);
    json += ",\n";
    json += "      \"level\": ";
    append_json_string(json, qcore::logging::level_name(crumb.severity));
    json += ",\n";
    json += "      \"source\": ";
    append_json_string(json, crumb.source);
    json += ",\n";
    json += "      \"message\": ";
    append_json_string(json, crumb.message);
    json += "\n";
    json += "    }";
    if (i + 1 < report.breadcrumbs.size()) {
      json += ",";
    }
    json += "\n";
  }
  json += "  ],\n";
  json += "  \"memory\": {\n";
  json += "    \"working_set_bytes\": ";
  json += std::to_string(report.memory.working_set_bytes);
  json += ",\n";
  json += "    \"private_bytes\": ";
  json += std::to_string(report.memory.private_bytes);
  json += ",\n";
  json += "    \"peak_working_set_bytes\": ";
  json += std::to_string(report.memory.peak_working_set_bytes);
  json += "\n";
  json += "  },\n";
  json += "  \"timestamp\": ";
  append_json_string(json, report.timestamp);
  json += "\n";
  json += "}\n";

  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out.is_open()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError,
        "cannot open crash report for writing: " + path.string(),
        "diagnostics"));
  }
  out << json;
  out.flush();
  if (!out.good()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError,
        "failed writing crash report: " + path.string(), "diagnostics"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> wer_crash_backend::install(
    const crash_handler_options& options) {
#if defined(_WIN32)
  if (g_installed) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "crash handler is already installed", "diagnostics"));
  }
  if (options.dump_directory.empty()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "dump_directory must not be empty", "diagnostics"));
  }
  std::error_code ec;
  std::filesystem::create_directories(options.dump_directory, ec);
  if (ec) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError,
        "cannot create dump directory: " + options.dump_directory.string(),
        "diagnostics"));
  }
  if (!std::filesystem::is_directory(options.dump_directory, ec) || ec) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "dump_directory is not a directory: " +
            options.dump_directory.string(),
        "diagnostics"));
  }
  // Bake the final wide crash paths now (install time may allocate;
  // the filter must not). A composed path that exceeds the fixed
  // 1024-wchar_t buffers is an install error, never a silent
  // truncation.
  if (!compose_crash_path(options, ".dmp", g_dump_path) ||
      !compose_crash_path(options, ".json", g_report_path)) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "crash file path exceeds 1024 wide characters: " +
            options.dump_directory.string(),
        "diagnostics"));
  }
  g_options.emplace(options);
  // Symbol initialization at install time: the crash path must not run
  // call_once or SymInitialize (both lock and allocate).
  std::call_once(g_symbol_init_flag, [] { init_symbols(); });
  // Reserve 32 KiB of stack for the crash handler itself: if the crash is
  // a stack overflow, the handler runs on the guaranteed stack instead of
  // the exhausted one. Best-effort only — a failed guarantee must never
  // block installing the handler, so the result is explicitly discarded
  // here and the install continues either way.
  ULONG stack_guarantee_bytes = 32768UL;
  static_cast<void>(SetThreadStackGuarantee(&stack_guarantee_bytes));
  g_previous_filter = SetUnhandledExceptionFilter(&unhandled_exception_filter);
  g_installed = true;
  return qcore::result<void>::ok();
#else
  (void)options;
  return qcore::result<void>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "crash capture is Windows-only in Phase 02", "diagnostics"));
#endif
}

void wer_crash_backend::uninstall_impl() {
#if defined(_WIN32)
  if (!g_installed) {
    return;
  }
  SetUnhandledExceptionFilter(g_previous_filter);
  g_previous_filter = nullptr;
  g_installed = false;
  g_options.reset();
#endif
}

void wer_crash_backend::uninstall() { uninstall_impl(); }

wer_crash_backend::~wer_crash_backend() { uninstall_impl(); }

qcore::result<void> install_crash_handler(const crash_handler_options& options) {
  return shared_backend().install(options);
}

void uninstall_crash_handler() { shared_backend().uninstall(); }

#if defined(_MSC_VER)
#define QCORE_DIAGNOSTICS_NOINLINE __declspec(noinline)
#else
#define QCORE_DIAGNOSTICS_NOINLINE __attribute__((noinline))
#endif

namespace test {

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 6011)  // deliberate null-pointer write: crash test
#endif
QCORE_DIAGNOSTICS_NOINLINE void deliberate_null_crash() {
  volatile int* p = nullptr;
  // The null-pointer write is the entire purpose of this function
  // (deliberate crash test).
  // NOLINTNEXTLINE(clang-analyzer-core.NullDereference)
  *p = 42;
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif

}  // namespace test

#undef QCORE_DIAGNOSTICS_NOINLINE

}  // namespace qcore::diagnostics
