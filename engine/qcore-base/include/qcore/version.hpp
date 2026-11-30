// qcore::version — engine version identity (Phase 1 minimal slice of qcore-base).
#pragma once

#include <string>

namespace qcore {

// Engine version components (0.2.0 — Phase 03 close: native Windows host).
int version_major();
int version_minor();
int version_patch();

// "0.2.0" — built from the components above.
std::string version_string();

// "QASSIMZ Core".
std::string engine_name();

}  // namespace qcore
