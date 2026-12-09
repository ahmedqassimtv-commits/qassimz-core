// PiPL resource reader.
//
// A PiPL (plug-in property list) is the resource an older Adobe plug-in used
// to declare its kind, name, category and parameters. None of the three
// fixtures carries one (their resource directories hold RT_VERSION and
// RT_MANIFEST only), so this reader is exercised by synthetic resources in
// the tests and by whatever a real PiPL-bearing plug-in turns out to contain.
//
// What is decoded: the property envelope (version, count, key, size) and the
// three properties whose encoding is a plain length-prefixed string or a
// four-character code ('kind', 'name', 'catg'). The 'parm' parameter block is
// NOT decoded: its layout has not been observed here, and ORDER 66 section
// 8.2 forbids filling an unobserved layout in from memory.
#pragma once

#include <cstdint>
#include <span>

#include "qcore/plugin/aex/module.hpp"
#include "qcore/result.hpp"

namespace qcore::plugin::aex::detail {

result<pipl_info> parse_pipl(std::span<const std::uint8_t> bytes);

}  // namespace qcore::plugin::aex::detail
