// engine/qcore-codec/include/qcore/codec/ffmpeg.hpp — the FFmpeg build the
// engine is linked against.
//
// ORDER: item 1 of the codec plan. This header exists to prove the dependency
// at build and test time: which FFmpeg, which libavcodec major, and whether the
// GPL build is the one that linked. The decode surface (MP4 + H.264 + AAC)
// lands in item 2 on top of it.
//
// FFmpeg is GPL-enabled by the owner's decision (2026-12-11): the product is not
// distributed for sale, so GPL components are acceptable. That decision is why
// `gpl_enabled` is part of the reported build info rather than an assumption -
// a link against a non-GPL FFmpeg is a licence fact, not a preference.
#pragma once

#include <string>

namespace qcore::codec {

struct ffmpeg_build_info {
  // av_version_info(), e.g. "9.1" or a git describe string.
  std::string version;
  // LIBAVCODEC_VERSION_MAJOR at compile time.
  int avcodec_major = 0;
  // avutil_license(), e.g. "GPL version 3 or later".
  std::string license;
  // True when the licence string names the GPL.
  bool gpl_enabled = false;
};

// The FFmpeg this translation unit was compiled and linked against.
ffmpeg_build_info build_info();

}  // namespace qcore::codec
