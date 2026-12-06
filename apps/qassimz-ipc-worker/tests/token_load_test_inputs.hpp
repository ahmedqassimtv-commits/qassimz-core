// F-19 test inputs, declared here and defined in a separate
// translation unit on purpose: /analyze propagates constants
// within one TU (through inline bodies, noinline helpers, and
// volatile reads), which turns the wipe assertions into
// constant comparisons (C6326). Inputs built across a TU
// boundary stay opaque to the analyzer, so the assertions
// remain about the parse's behaviour.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

std::string OpaqueTokenText(const char* seed);
std::vector<std::uint8_t> OpaqueTokenBytes(
    std::initializer_list<std::uint8_t> bytes);
