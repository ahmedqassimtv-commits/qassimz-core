// engine/qcore-codec/src/ffmpeg.cpp — the FFmpeg dependency probe: which build
// is linked, and which licence it carries.
#include "qcore/codec/ffmpeg.hpp"

// FFmpeg's public API is C. Its headers normally guard themselves with
// extern "C", but on the pinned port (ffmpeg 9.1, vcpkg baseline ba33ef1a) the
// two string probes below came out C++-mangled and the link failed:
//
//   qcore-codec.lib(ffmpeg.cpp.obj) : error LNK2019: unresolved external
//   symbol "char const * __cdecl av_version_info(void)"
//   (?av_version_info@@YAPEBDXZ) referenced in function ...
//
// A mangled reference means the declaration this translation unit saw had C++
// linkage, so the include is wrapped explicitly instead of trusting the guard.
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

#include <string_view>

namespace qcore::codec {
namespace {

bool names_gpl(std::string_view license) {
  // avutil_license() returns one of "GPL version 2 or later", "GPL version 3 or
  // later", "LGPL version 2.1 or later" or "nonfree and unredistributable".
  // "GPL" is a substring of "LGPL", so a plain find() reports the LGPL build as
  // GPL - and it did: the first run of the test that replaced the GPL assertion
  // failed on the LGPL build for exactly this reason. The match is therefore a
  // standalone "GPL": the letters must not be preceded by 'L'. "AGPL" is not
  // preceded by 'L', so it is still caught.
  constexpr std::string_view marker = "GPL";
  for (std::size_t at = license.find(marker); at != std::string_view::npos;
       at = license.find(marker, at + 1)) {
    if (at == 0 || license[at - 1] != 'L') {
      return true;
    }
  }
  return false;
}

}  // namespace

ffmpeg_build_info build_info() {
  ffmpeg_build_info info;
  const char* version = av_version_info();
  info.version = version != nullptr ? version : "";
  info.avcodec_major = LIBAVCODEC_VERSION_MAJOR;
  const char* license = avutil_license();
  info.license = license != nullptr ? license : "";
  info.gpl_enabled = names_gpl(info.license);
  return info;
}

}  // namespace qcore::codec
