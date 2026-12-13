// engine/qcore-host/tests/teardown_close_report.hpp — the webview close's own
// duration, carried out of the test process in a file the CI gate echoes.
//
// Why a file and not a gtest property: RecordProperty() writes into gtest's own
// XML, and ctest's --output-junit drops it. Measured on a two-test binary here:
// gtest's XML carries <properties><property name="webview_close_ms" .../>, and
// the junit ctest writes from the same run has no <properties> element at all.
// A property route would record the number and lose it, with nothing failing.
//
// Why the number matters: the teardown watchdog terminates the process when a
// step overruns its deadline, so a slow close is normally observed only as
// "the watchdog fired at 30 s", which censors the real duration. Every close
// that finishes writes its measured elapsed_ms here, so CI produces the
// uncensored distribution instead of a pile of censored ones.
#pragma once

#include <fstream>
#include <string>

#include "gtest/gtest.h"
#include "qcore/logging.hpp"

#ifndef QCORE_TEARDOWN_CLOSE_OUTPUT
#define QCORE_TEARDOWN_CLOSE_OUTPUT "teardown-close.txt"
#endif

namespace qcore::host::test {

// Appends one MEASURE line for the newest completed webview-close record in the
// breadcrumbs, on either path: `webview_close` from the ordered shutdown or
// `webview_close_destructor` from the destructor.
//
// A missing record fails the test rather than writing nothing. That is the
// whole point: a report that silently omits the number would make every run
// look clean, which is the failure mode this project has paid for four times
// today.
inline void record_teardown_close_report() {
  // One value per distinct step, because the two are different closes: the
  // ordered path's `webview_close` closes a live webview during shutdown, and
  // `webview_close_destructor` runs afterwards on a host that has already
  // closed its webview. Reporting only the newest would print the destructor's
  // near-zero and hide the real one, which is exactly the number this exists
  // to produce.
  std::string ordered_ms;
  std::string destructor_ms;
  for (const auto& record :
       qcore::logging::logger::instance().recent_breadcrumbs(256)) {
    if (record.message != "teardown step completed") {
      continue;
    }
    std::string record_step;
    std::string record_elapsed;
    for (const auto& field : record.fields) {
      if (field.key == "step") {
        record_step = field.value;
      } else if (field.key == "elapsed_ms") {
        record_elapsed = field.value;
      }
    }
    if (record_step == "webview_close") {
      ordered_ms = record_elapsed;  // oldest to newest: last wins
    } else if (record_step == "webview_close_destructor") {
      destructor_ms = record_elapsed;
    }
  }
  if (ordered_ms.empty() && destructor_ms.empty()) {
    ADD_FAILURE() << "no completed webview close record in the breadcrumbs: "
                     "the close duration would be lost, and an absent number "
                     "must not read as a fast one";
    return;
  }
  std::ofstream out(QCORE_TEARDOWN_CLOSE_OUTPUT, std::ios::app);
  if (!out) {
    ADD_FAILURE() << "could not open " << QCORE_TEARDOWN_CLOSE_OUTPUT
                  << " to record the webview close duration";
    return;
  }
  if (!ordered_ms.empty()) {
    out << "MEASURE teardown-close step=webview_close elapsed_ms=" << ordered_ms
        << '\n';
  }
  if (!destructor_ms.empty()) {
    out << "MEASURE teardown-close step=webview_close_destructor elapsed_ms="
        << destructor_ms << '\n';
  }
}

}  // namespace qcore::host::test
