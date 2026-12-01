#include "qcore/version.hpp"

// PROOF (temporary): clean touch — this file must exit 0 in the proof run.

namespace qcore {

namespace {
constexpr int kMajor = 0;
constexpr int kMinor = 2;
constexpr int kPatch = 0;
}  // namespace

int version_major() { return kMajor; }
int version_minor() { return kMinor; }
int version_patch() { return kPatch; }

std::string version_string() {
  return std::to_string(kMajor) + "." + std::to_string(kMinor) + "." +
         std::to_string(kPatch);
}

std::string engine_name() { return "QASSIMZ Core"; }

}  // namespace qcore
