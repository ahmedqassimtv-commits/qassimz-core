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

#include "crash_format.hpp"
#include "qcore/build_info.hpp"
#include "qcore/path_text.hpp"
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

}  // namespace

namespace detail {

std::size_t prune_old_dumps(const std::filesystem::path& directory,
                            std::string_view prefix,
                            std::size_t max_files) {
  if (max_files == 0) {
    return 0;
  }
  std::error_code ec;
  struct dump_entry {
    std::filesystem::path path;
    std::filesystem::file_time_type modified;
    std::string name;
  };
  std::vector<dump_entry> dumps;
  const std::string wanted_prefix = std::string(prefix) + "-";
  for (std::filesystem::directory_iterator it(directory, ec), end;
       !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec) || ec) {
      continue;
    }
    const std::string name = qcore::path_to_utf8(it->path().filename());
    if (!name.starts_with(wanted_prefix) || !name.ends_with(".dmp")) {
      continue;
    }
    const std::filesystem::file_time_type modified =
        it->last_write_time(ec);
    if (ec) {
      continue;
    }
    dumps.push_back(dump_entry{it->path(), modified, name});
  }
  if (dumps.size() <= max_files) {
    return 0;
  }
  std::sort(dumps.begin(), dumps.end(),
            [](const dump_entry& a, const dump_entry& b) {
              if (a.modified != b.modified) {
                return a.modified > b.modified;
              }
              return a.name > b.name;
            });
  std::size_t removed = 0;
  for (std::size_t i = max_files; i < dumps.size(); ++i) {
    std::error_code remove_ec;
    if (std::filesystem::remove(dumps[i].path, remove_ec)) {
      ++removed;
    }
    std::filesystem::path report = dumps[i].path;
    report.replace_extension(".json");
    static_cast<void>(std::filesystem::remove(report, remove_ec));
  }
  return removed;
}

}  // namespace detail

namespace {

std::string format_hex_address(std::uintptr_t address) {
  char buffer[24];
  std::snprintf(buffer, sizeof(buffer), "0x%016llX",
                static_cast<unsigned long long>(address));
  return std::string(buffer);
}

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
LPTOP_LEVEL_EXCEPTION_FILTER g_previous_filter = nullptr;
// DIAG-03: the installed flag is the publication point between
// install()/uninstall() and the crash filter. install() fills the
// path/text buffers first, registers the filter, then stores true
// with release semantics; the filter loads with acquire semantics
// and only reads the buffers after observing true. uninstall()
// restores the previous filter first, then stores false — and never
// zeroes the path buffers, so a filter invocation already in flight
// keeps reading intact paths (a live unhandled-exception filter
// ends the process, so no later install can overwrite the buffers
// under it).
std::atomic<bool> g_installed{false};
std::once_flag g_symbol_init_flag;

// Re-entrancy guard: the first filter entry proceeds; any second
// entry (concurrent crash, or a crash inside the handler itself)
// returns immediately. Reset on install/uninstall.
detail::reentrancy_guard g_guard;

// Fixed crash-path storage (static, zero-initialized): the filter
// formats the whole report into g_report_json and writes it with
// WriteFile — no allocation anywhere in our code.
std::array<char, 65536> g_report_json{};

// Static identity text, rendered at install time: version_string()
// and friends return std::string by value, so the filter must never
// hold string_views into their temporaries (CI run #65 caught exactly
// that dangling-handle bug). The filter views these buffers instead.
std::array<char, 64> g_version_text{};
std::array<char, 64> g_commit_text{};
std::array<char, 32> g_build_type_text{};
std::array<char, 128> g_compiler_text{};

template <std::size_t N>
void render_static_text(std::array<char, N>& dest, std::string_view value) {
  const std::size_t count = std::min(value.size(), N - 1);
  const char* source = value.data();
  if (source != nullptr && count > 0) {
    std::memcpy(dest.data(), source, count);
  }
  dest[count] = '\0';
}
std::array<detail::fixed_frame, 64> g_frames{};
std::array<void*, 64> g_addresses{};
std::array<qcore::logging::breadcrumb_snapshot, 32> g_breadcrumbs{};

// Final crash file paths, baked at install time (v0.2.1): the filter
// performs zero path work and zero allocation. 1024 wide chars covers
// any realistic %LOCALAPPDATA% path; install() rejects longer composed
// paths with kInvalidArgument (documented in diagnostics.hpp).
constexpr std::size_t kMaxCrashPathChars = 1024;
std::array<wchar_t, kMaxCrashPathChars> g_dump_path{};
std::array<wchar_t, kMaxCrashPathChars> g_report_path{};

// Composes <dump_directory>\<prefix>-<pid><extension> as a wide UTF-16 path
// into `out` without passing through the ANSI code page (A-35). Returns false
// when the composed path does not fit.
bool compose_crash_path(const crash_handler_options& options,
                        const char* extension,
                        std::array<wchar_t, kMaxCrashPathChars>& out) {
  std::string file_name = options.dump_prefix;
  file_name += "-";
  file_name += std::to_string(GetCurrentProcessId());
  file_name += extension;
  const std::filesystem::path composed =
      options.dump_directory / qcore::path_from_utf8(file_name);
  const std::wstring& wide = composed.native();
  if (wide.size() >= out.size()) {
    return false;
  }
  std::memcpy(out.data(), wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
  return true;
}

// Points SymInitialize at the executable's directory so the matching PDB
// is used for symbol resolution. Runs once per process (at install time
// when the handler is installed; lazily for standalone stack captures).
// DbgHelp is not thread-safe: every Sym* call in this file runs under
// g_dbghelp_lock. The normal capture path takes it exclusively; the
// crash filter only try-acquires it, because blocking there could
// deadlock the crash path (the thread holding DbgHelp may be the one
// that crashed, or may never run again). When the try-acquire fails,
// each fixed_frame keeps only its raw address (leaving function/file
// empty and line == 0), paired with the top-level fixed_crash_data
// module_base for offline symbolization instead of resolving inline.
SRWLOCK g_dbghelp_lock = SRWLOCK_INIT;

struct dbghelp_lock_guard {
  dbghelp_lock_guard() { ::AcquireSRWLockExclusive(&g_dbghelp_lock); }
  ~dbghelp_lock_guard() { ::ReleaseSRWLockExclusive(&g_dbghelp_lock); }
  dbghelp_lock_guard(const dbghelp_lock_guard&) = delete;
  dbghelp_lock_guard& operator=(const dbghelp_lock_guard&) = delete;
  dbghelp_lock_guard(dbghelp_lock_guard&&) = delete;
  dbghelp_lock_guard& operator=(dbghelp_lock_guard&&) = delete;
};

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
  dbghelp_lock_guard dbghelp_lock;
  for (USHORT i = 0; i < captured; ++i) {
    stack_frame frame;
    frame.address =
        format_hex_address(reinterpret_cast<std::uintptr_t>(addresses[i]));
    resolve_frame(process, addresses[i], frame);
    frames.push_back(std::move(frame));
  }
  return frames;
}

bool write_minidump(EXCEPTION_POINTERS* exception_pointers,
                    std::uint32_t& dump_error) {
  // Wide API on the install-time-prepared path: non-ANSI dump
  // directories (e.g. Arabic %LOCALAPPDATA%) work, and the crash path
  // allocates nothing to build the name.
  const HANDLE file = CreateFileW(g_dump_path.data(), GENERIC_WRITE, 0,
                                  nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    dump_error = static_cast<std::uint32_t>(GetLastError());
    return false;
  }
  MINIDUMP_EXCEPTION_INFORMATION info{};
  info.ThreadId = GetCurrentThreadId();
  info.ExceptionPointers = exception_pointers;
  info.ClientPointers = FALSE;
  const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(),
                                    file, MiniDumpNormal, &info, nullptr,
                                    nullptr);
  dump_error = ok != 0 ? 0U : static_cast<std::uint32_t>(GetLastError());
  CloseHandle(file);
  return ok != 0;
}

// Base address of the module containing `address` (needed to compute RVAs
// for offline symbolization). Falls back to the executable's own base.
// Fixed-buffer form: returns the raw address, allocates nothing.
std::uint64_t module_base_for_address(void* address) {
  HMODULE module = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(address), &module) != 0) {
    MODULEINFO info{};
    if (GetModuleInformation(GetCurrentProcess(), module, &info,
                             sizeof(info)) != 0) {
      return reinterpret_cast<std::uint64_t>(info.lpBaseOfDll);
    }
  }
  const HMODULE exe_module = GetModuleHandleW(nullptr);
  if (exe_module != nullptr) {
    MODULEINFO info{};
    if (GetModuleInformation(GetCurrentProcess(), exe_module, &info,
                             sizeof(info)) != 0) {
      return reinterpret_cast<std::uint64_t>(info.lpBaseOfDll);
    }
  }
  return 0;
}

// Resolves one frame into fixed storage. DbgHelp may allocate
// internally (accepted, same class as MiniDumpWriteDump); our code
// only bounded-copies out of stack buffers.
void resolve_frame_fixed(HANDLE process, void* address,
                         detail::fixed_frame& frame) {
  frame.address = reinterpret_cast<std::uint64_t>(address);
  alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256] = {};
  auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
  symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
  symbol->MaxNameLen = 255;
  DWORD64 displacement = 0;
  if (SymFromAddr(process, reinterpret_cast<DWORD64>(address), &displacement,
                  symbol) != 0) {
    const std::size_t count =
        std::min<std::size_t>(symbol->NameLen, sizeof(frame.function) - 1);
    std::memcpy(frame.function, symbol->Name, count);
    frame.function[count] = '\0';
  }
  IMAGEHLP_LINE64 line{};
  line.SizeOfStruct = sizeof(line);
  DWORD line_displacement = 0;
  if (SymGetLineFromAddr64(process, reinterpret_cast<DWORD64>(address),
                           &line_displacement, &line) != 0 &&
      line.FileName != nullptr) {
    std::size_t count = 0;
    while (count + 1 < sizeof(frame.file) && line.FileName[count] != '\0') {
      frame.file[count] = line.FileName[count];
      ++count;
    }
    frame.file[count] = '\0';
    frame.line = line.LineNumber;
  }
}

// Writes the formatted report with CreateFileW + WriteFile. Best
// effort: any failure is swallowed (the process is terminating).
void write_report_file(const char* data, std::size_t length) {
  const HANDLE file = CreateFileW(g_report_path.data(), GENERIC_WRITE, 0,
                                  nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  std::size_t written_total = 0;
  while (written_total < length) {
    DWORD written = 0;
    const DWORD chunk = static_cast<DWORD>(
        std::min<std::size_t>(length - written_total, 0x7FFFFFFFU));
    if (WriteFile(file, data + written_total, chunk, &written, nullptr) ==
            0 ||
        written == 0) {
      break;
    }
    written_total += written;
  }
  CloseHandle(file);
}

LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* exception_pointers) {
  try {
    if (exception_pointers == nullptr) {
      return EXCEPTION_CONTINUE_SEARCH;
    }
    // DIAG-03: publish check — a crash in the install window (filter
    // registered, flag not yet stored) falls through to the default
    // handling instead of reading half-published state.
    if (!g_installed.load(std::memory_order_acquire)) {
      return EXCEPTION_CONTINUE_SEARCH;
    }
    // Re-entrancy guard FIRST: a second entry (concurrent crash, or a
    // crash inside this handler) returns immediately — no dump
    // attempt, no log, no allocation.
    if (!g_guard.try_enter()) {
      return EXCEPTION_EXECUTE_HANDLER;
    }
    // Dump first; dump_written records the real outcome and is only
    // written into the report afterwards. The report is attempted
    // even when the dump failed.
    std::uint32_t dump_error = 0;
    const bool dump_written = write_minidump(exception_pointers, dump_error);

    const EXCEPTION_RECORD* exception_record =
        exception_pointers->ExceptionRecord;
    detail::fixed_crash_data data;
    // Views over the install-time-rendered static text (never into
    // version_string() temporaries).
    data.version = std::string_view(g_version_text.data());
    data.git_commit = std::string_view(g_commit_text.data());
    data.build_type = std::string_view(g_build_type_text.data());
    data.compiler = std::string_view(g_compiler_text.data());
    if (exception_record != nullptr) {
      data.exception_code_value = exception_record->ExceptionCode;
      data.exception_address =
          reinterpret_cast<std::uint64_t>(exception_record->ExceptionAddress);
      data.module_base =
          module_base_for_address(exception_record->ExceptionAddress);
    }
    data.dump_written = dump_written;
    data.dump_error = dump_error;
    data.pid = static_cast<std::uint32_t>(GetCurrentProcessId());

    SYSTEMTIME time{};
    GetSystemTime(&time);
    detail::format_timestamp_utc(
        data.timestamp,
        detail::utc_timestamp_parts{static_cast<unsigned>(time.wYear),
                                    static_cast<unsigned>(time.wMonth),
                                    static_cast<unsigned>(time.wDay),
                                    static_cast<unsigned>(time.wHour),
                                    static_cast<unsigned>(time.wMinute),
                                    static_cast<unsigned>(time.wSecond)});

    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(
            GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
            sizeof(counters)) != 0) {
      data.working_set_bytes =
          static_cast<std::uint64_t>(counters.WorkingSetSize);
      data.private_bytes = static_cast<std::uint64_t>(counters.PrivateUsage);
      data.peak_working_set_bytes =
          static_cast<std::uint64_t>(counters.PeakWorkingSetSize);
    }

    const HANDLE process = GetCurrentProcess();
    const USHORT captured = CaptureStackBackTrace(
        0, static_cast<DWORD>(g_addresses.size()), g_addresses.data(),
        nullptr);
    const bool can_symbolize =
        ::TryAcquireSRWLockExclusive(&g_dbghelp_lock) != FALSE;
    for (USHORT i = 0; i < captured; ++i) {
      if (can_symbolize) {
        resolve_frame_fixed(process, g_addresses[i], g_frames[i]);
      } else {
        g_frames[i] = detail::fixed_frame{};
        g_frames[i].address = static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(g_addresses[i]));
      }
    }
    if (can_symbolize) {
      ::ReleaseSRWLockExclusive(&g_dbghelp_lock);
    }
    data.frames = std::span<const detail::fixed_frame>(g_frames.data(),
                                                       captured);

    bool breadcrumbs_available = false;
    const std::size_t crumb_count =
        qcore::logging::logger::copy_recent_breadcrumbs_if_constructed(
            std::span<qcore::logging::breadcrumb_snapshot>(g_breadcrumbs),
            &breadcrumbs_available);
    data.breadcrumbs_available = breadcrumbs_available;
    data.breadcrumbs =
        std::span<const qcore::logging::breadcrumb_snapshot>(
            g_breadcrumbs.data(), crumb_count);

    const std::size_t report_length = detail::format_crash_report_fixed(
        std::span<char>(g_report_json), data);
    write_report_file(g_report_json.data(), report_length);
  } catch (...) {
    // The process is already crashing: never let an exception escape
    // the unhandled-exception filter. This catch path allocates
    // nothing and only returns the termination verdict.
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
  // Same key order as the fixed-buffer crash writer
  // (detail::format_crash_report_fixed): core fields first, then
  // stack_trace, then breadcrumbs. The schema-parity test pins this.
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
  json += "  \"dump_written\": ";
  json += report.dump_written ? "true" : "false";
  json += ",\n";
  json += "  \"dump_error\": ";
  json += std::to_string(report.dump_error);
  json += ",\n";
  json += "  \"report_truncated\": ";
  json += report.report_truncated ? "true" : "false";
  json += ",\n";
  json += "  \"breadcrumbs_available\": ";
  json += report.breadcrumbs_available ? "true" : "false";
  json += ",\n";
  json += "  \"pid\": ";
  json += std::to_string(report.pid);
  json += ",\n";
  json += "  \"timestamp\": ";
  append_json_string(json, report.timestamp);
  json += ",\n";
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
  if (!report.stack_trace.empty()) {
    json += "  ";
  }
  json += "],\n";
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
  if (!report.breadcrumbs.empty()) {
    json += "  ";
  }
  json += "]\n";
  json += "}\n";

  // ofstream(path) directly: the path overload keeps non-ANSI paths
  // intact on Windows (path.string() would round-trip through the
  // ANSI code page).
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out.is_open()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError, "cannot open crash report for writing",
        "diagnostics"));
  }
  out << json;
  out.flush();
  if (!out.good()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError, "failed writing crash report",
        "diagnostics"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> wer_crash_backend::install(
    const crash_handler_options& options) {
#if defined(_WIN32)
  if (g_installed.load(std::memory_order_acquire)) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "crash handler is already installed", "diagnostics"));
  }
  if (options.dump_directory.empty()) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "dump_directory must not be empty", "diagnostics"));
  }
  if (options.dump_prefix.empty() || options.dump_prefix == "." ||
      options.dump_prefix == ".." ||
      options.dump_prefix.find_first_of("/\\:") != std::string::npos) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "dump_prefix must be a non-empty file name prefix without path "
        "separators",
        "diagnostics"));
  }
  std::error_code ec;
  std::filesystem::create_directories(options.dump_directory, ec);
  if (ec) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError,
        "cannot create dump directory: " +
            qcore::path_to_utf8(options.dump_directory),
        "diagnostics"));
  }
  // DIAG-01: bound the dump directory before this process can add
  // to it (install time may allocate and touch the filesystem; the
  // crash filter never does).
  static_cast<void>(detail::prune_old_dumps(
      options.dump_directory, options.dump_prefix, options.max_dump_files));
  if (!std::filesystem::is_directory(options.dump_directory, ec) || ec) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "dump_directory is not a directory: " +
            qcore::path_to_utf8(options.dump_directory),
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
            qcore::path_to_utf8(options.dump_directory),
        "diagnostics"));
  }
  // Fresh guard for this installation (a previous install/uninstall
  // cycle must not leave the guard latched).
  g_guard.reset();
  // Render the static identity text the filter will view.
  render_static_text(g_version_text, qcore::version_string());
  render_static_text(g_commit_text, qcore::git_commit());
  render_static_text(g_build_type_text, qcore::build_type());
  render_static_text(g_compiler_text,
                     std::string(qcore::compiler_name()) + " " +
                         std::string(qcore::compiler_version()));
  // Ensure the process-wide logger singleton is constructed before any
  // crash can invoke the filter (constructing it inside the filter would
  // allocate and lock on a possibly corrupted heap).
  static_cast<void>(qcore::logging::logger::instance());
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
  g_installed.store(true, std::memory_order_release);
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
  if (!g_installed.load(std::memory_order_acquire)) {
    return;
  }
  SetUnhandledExceptionFilter(g_previous_filter);
  g_previous_filter = nullptr;
  g_installed.store(false, std::memory_order_release);
  g_guard.reset();
  // DIAG-03: g_dump_path/g_report_path are intentionally NOT zeroed
  // here — see the g_installed comment. The next install overwrites
  // them before publishing again.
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
