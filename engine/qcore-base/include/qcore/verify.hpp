// QCORE_VERIFY — always-on contract check (defect sweep BASE-02).
//
// assert() vanishes under NDEBUG, which turned result::value() on an
// error (and json as_*() on a wrong kind) into silent UB in release
// builds. QCORE_VERIFY is the replacement for checks whose violation
// is a programmer error with no safe fallback: it reports the failed
// condition and aborts in EVERY build configuration. It is not for
// input validation — untrusted input keeps flowing through
// qcore::result errors.
#pragma once

#include <cstdio>
#include <cstdlib>

#define QCORE_VERIFY(condition)                                       \
  do {                                                                \
    if (!(condition)) {                                               \
      std::fprintf(stderr, "QCORE_VERIFY failed: %s (%s:%d)\n",       \
                   #condition, __FILE__, __LINE__);                   \
      std::abort();                                                   \
    }                                                                 \
  } while (false)
