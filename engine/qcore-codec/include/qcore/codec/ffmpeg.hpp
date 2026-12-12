// engine/qcore-codec/include/qcore/codec/ffmpeg.hpp — the FFmpeg build the
// engine is linked against.
//
// ORDER: item 1 of the codec plan. This header exists to prove the dependency
// at build and test time: which FFmpeg, which libavcodec major, and which
// licence the linked build carries. The decode surface (MP4 + H.264 + AAC)
// lands in item 2 on top of it.
//
// FFmpeg is LGPL-only and dynamically linked by the owner's decision
// (2026-12-12, superseding the 2026-12-11 GPL decision): the engine stays
// closed source, and the LGPL permits that while the libraries travel as
// separate, replaceable DLLs. That is why `gpl_enabled` and `license` are part
// of the reported build info rather than an assumption - which licence was
// linked is a fact about the binary, not a preference, and
// `.github/scripts/check_ffmpeg_licence.py` guards the other end of it.
#pragma once

#include <string>

namespace qcore::codec {

struct ffmpeg_build_info {
  // av_version_info(), e.g. "9.1" or a git describe string.
  std::string version;
  // LIBAVCODEC_VERSION_MAJOR at compile time.
  int avcodec_major = 0;
  // avutil_license(), e.g. "LGPL version 2.1 or later".
  std::string license;
  // True when the licence string names the GPL or the AGPL. False for the LGPL
  // build, which is the one this tree links: "GPL" is a substring of "LGPL", so
  // the test is a standalone token rather than a substring search.
  bool gpl_enabled = false;
};

// The FFmpeg this translation unit was compiled and linked against.
ffmpeg_build_info build_info();

}  // namespace qcore::codec
