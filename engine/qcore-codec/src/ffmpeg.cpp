// engine/qcore-codec/src/ffmpeg.cpp — the FFmpeg dependency probe.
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
  return license.find("GPL") != std::string_view::npos;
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
