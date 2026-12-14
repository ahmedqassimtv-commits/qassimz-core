// qcore::security::codec_pin — the codec pin policy (REG-267).
// Pure C++20 public header: no windows.h, no vendor headers. The Windows
// worker measures digests and loads the modules; this header decides what may
// load and says why in the words the log and the page use.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "qcore/result.hpp"
#include "qcore/security/crypto.hpp"

namespace qcore::security {

// The file a user writes beside the codec DLLs to accept a replacement build.
// It has to be discoverable from the refusal itself, not only from a doc.
inline constexpr std::string_view kCodecReplacementOptInFile = "REPLACEMENT.txt";

// One codec runtime file: the name inside worker-codecs and the digest the
// build pinned for it. Names compare case-insensitively, because the staged
// inventory is lowercased while Windows file names are not case-sensitive.
struct codec_pin_entry {
  std::string name;
  sha256_digest digest;
};

// The facts the loader measures about a loaded module, in the terms the
// interface check uses (LGPL 2.1 section 6(b): interface-compatible with the
// version the work was made with). Only the checks that ran are meaningful;
// `detail` names the first failure for the log.
struct codec_interface_facts {
  bool version_matches{true};
  bool licence_is_lgpl{true};
  bool exports_resolve{true};
  std::string detail;
};

enum class codec_load_state : std::uint8_t {
  pinned,             // digest matches the pin: the packaged path
  replacement,        // digest differs, the user opted in, the interface passes
  refused_mismatch,   // digest differs and there is no opt-in
  refused_interface,  // digest differs, opt-in present, the interface check failed
};

struct codec_load_decision {
  codec_load_state state{codec_load_state::pinned};
  bool load{false};
  bool replacement{false};
  // Why, in the words the log and the page use. Empty when the file is pinned.
  std::string reason;
};

// A pinned set and the set measured on disk. Named so the two spans cannot be
// swapped at a call site.
struct codec_pin_sets {
  std::span<const codec_pin_entry> pinned;
  std::span<const codec_pin_entry> measured;
};

// Verifies a measured set against the pin: every pinned file must be present
// with a matching digest, the pin may not name a file twice, and a measured
// file the pin does not name is a failure - an added DLL must not ride along.
// Both sides are compared as sets; order does not matter.
qcore::result<void> verify_codec_pin_set(const codec_pin_sets& sets);

// What the loader measured about one file before it loaded anything.
struct codec_measurement {
  bool digest_matches{false};
  bool replacement_opt_in{false};
};

// Decides whether one file may load. `measurement` is what the loader measured,
// `facts` are the interface checks for the loaded module (consulted only when
// the digest differs, because pinned bytes are the ones the build shipped).
codec_load_decision decide_codec_load(std::string_view name,
                                      const codec_measurement& measurement,
                                      const codec_interface_facts& facts);

// Lowercase hex of a digest, for log lines and the pin listing.
std::string codec_digest_hex(const sha256_digest& digest);

}  // namespace qcore::security
