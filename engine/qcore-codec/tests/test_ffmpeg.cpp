// engine/qcore-codec/tests/test_ffmpeg.cpp — the dependency is wired, and it is
// the GPL build the owner chose.
#include "qcore/codec/ffmpeg.hpp"

#include <gtest/gtest.h>

#include <string>

namespace {

TEST(CodecFfmpeg, ReportsTheLinkedBuild) {
  const qcore::codec::ffmpeg_build_info info = qcore::codec::build_info();
  EXPECT_FALSE(info.version.empty()) << "av_version_info() returned nothing";
  EXPECT_GT(info.avcodec_major, 0) << "libavcodec major version is unset";
  EXPECT_FALSE(info.license.empty()) << "avutil_license() returned nothing";
}

TEST(CodecFfmpeg, LinksTheGplBuildTheOwnerChose) {
  // The owner's decision (2026-12-11): full FFmpeg with GPL components, because
  // the product is not distributed for sale. If this ever fails, the dependency
  // was reconfigured without the licence decision being revisited.
  const qcore::codec::ffmpeg_build_info info = qcore::codec::build_info();
  EXPECT_TRUE(info.gpl_enabled)
      << "linked FFmpeg is not GPL-enabled; license=" << info.license;
}

}  // namespace
