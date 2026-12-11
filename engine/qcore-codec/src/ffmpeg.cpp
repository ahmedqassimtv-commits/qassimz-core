// engine/qcore-codec/src/ffmpeg.cpp — the FFmpeg dependency probe.
#include "qcore/codec/ffmpeg.hpp"

#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>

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
