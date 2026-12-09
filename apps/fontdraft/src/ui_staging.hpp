// apps/fontdraft/src/ui_staging.hpp — where the panel is served from.
//
// The panel used to be served straight out of the folder the archive was
// extracted to. On the owner's machine that folder is inside OneDrive, under
// a Documents folder whose name is Arabic, and every navigation from it
// failed even though the virtual-host mapping was accepted: a failed
// SetVirtualHostNameToFolderMapping fails startup, and the app started, so
// the browser process could not read the folder it had been pointed at.
//
// The app therefore stops depending on where it was extracted. At startup it
// copies the panel into its own data folder (%LOCALAPPDATA%\QASSIMZ.FontDraft
// \ui), which is local, ASCII and not synced, and the virtual host is mapped
// there. This header is the portable half of that: classify the source path,
// copy the assets with verification, and prove the copy is readable before
// anything is mapped to it. Portable so the tests run on the Linux leg too.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qassimz::fontdraft {

// What kind of path the panel is being served from. This is a diagnosis, not
// a refusal: every kind is staged and served the same way. It exists so the
// next log line says which condition was actually present on the machine,
// instead of leaving two candidates to argue.
enum class ui_path_kind {
  missing,          // the folder is not there at all
  local_ascii,      // every component ASCII, no reparse point on the way
  local_non_ascii,  // a component has non-ASCII characters
  unc,              // \\server\share\...
  reparse_point,    // the folder or one of its ancestors is a reparse point
};

std::string_view to_string(ui_path_kind kind);

struct ui_path_report {
  ui_path_kind kind{ui_path_kind::missing};
  bool has_non_ascii{false};
  bool is_unc{false};
  bool is_reparse{false};
  // The first component with non-ASCII characters, UTF-8. Empty when every
  // component is ASCII.
  std::string non_ascii_component;
  // The deepest component that is a reparse point, UTF-8. Empty when none is.
  std::string reparse_component;
};

// Classifies `folder` and its ancestors. Never throws: a path that cannot be
// inspected classifies as ui_path_kind::missing.
ui_path_report classify_ui_path(const std::filesystem::path& folder);

// One line for the log and the dialog, e.g. "ascii-local", "unc",
// "non-ascii: <component>", "reparse: <component>", or several joined with
// "; " when more than one condition holds.
std::string ui_path_verdict(const ui_path_report& report);

// UTF-8 text for a path, for the log line and the dialog. Never throws: a
// path that cannot be represented comes back as "<unrepresentable path>".
std::string path_to_utf8(const std::filesystem::path& value);

struct staged_ui {
  std::size_t files{0};
  std::uintmax_t bytes{0};
};

// Copies every regular file under `source` into `destination`, creating it if
// needed and removing files the source no longer has (so a stale page can
// never be served). Each file is read once, hashed with SHA-256, written to a
// temporary name beside its target, read back, hashed again, and only then
// renamed into place: a torn or truncated copy cannot reach the virtual host.
//
// Errors: kNotFound when `source` is not a directory; kIoError when a file
// cannot be read, written or verified; kUnsupported when one file is larger
// than the 4 MiB cap (a panel asset is a page, a script or a stylesheet).
qcore::result<staged_ui> stage_ui_assets(const std::filesystem::path& source,
                                         const std::filesystem::path& destination);

// Opens and reads every one of `required` (relative to `folder`), returning
// kNotFound or kIoError naming the first that cannot be read. Runs before the
// virtual host is mapped: if the copy succeeds and this fails, the problem is
// not the source path.
qcore::result<void> verify_ui_assets_readable(
    const std::filesystem::path& folder,
    const std::vector<std::string>& required);

// The files the panel cannot work without. One list, used by the app and by
// the tests, so a page added to the panel and forgotten here shows up as a
// failure rather than as a missing file at runtime.
const std::vector<std::string>& required_ui_assets();

}  // namespace qassimz::fontdraft
