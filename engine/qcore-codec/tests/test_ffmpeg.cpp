// engine/qcore-codec/tests/test_ffmpeg.cpp — the dependency is wired, it is the
// LGPL build the owner chose, and it is linked as a separate DLL.
#include "qcore/codec/ffmpeg.hpp"

#include <gtest/gtest.h>

#include <windows.h>

#include <psapi.h>

#include <string>
#include <string_view>

namespace {

TEST(CodecFfmpeg, ReportsTheLinkedBuild) {
  const qcore::codec::ffmpeg_build_info info = qcore::codec::build_info();
  EXPECT_FALSE(info.version.empty()) << "av_version_info() returned nothing";
  EXPECT_GT(info.avcodec_major, 0) << "libavcodec major version is unset";
  EXPECT_FALSE(info.license.empty()) << "avutil_license() returned nothing";
}

TEST(CodecFfmpeg, LinksTheLgplBuildTheOwnerChose) {
  // The owner's decision (2026-12-12, superseding 2026-12-11): FFmpeg with the
  // LGPL-only component set, dynamically linked, because the engine stays closed
  // source. If this fails, the dependency was reconfigured without the licence
  // decision being revisited: docs/adr/ADR-001-codec-boundary.md records the
  // decision and .github/scripts/check_ffmpeg_licence.py guards the manifest.
  const qcore::codec::ffmpeg_build_info info = qcore::codec::build_info();
  EXPECT_FALSE(info.gpl_enabled)
      << "the linked FFmpeg reports the GPL; license=" << info.license;
  EXPECT_NE(info.license.find("LGPL"), std::string::npos)
      << "the linked FFmpeg is not the LGPL build; license=" << info.license;
  EXPECT_EQ(info.license.find("nonfree"), std::string::npos)
      << "the linked FFmpeg is a nonfree build; license=" << info.license;
}

TEST(CodecFfmpeg, LinksFfmpegAsASeparateModule) {
  // The LGPL permits a closed-source engine only while FFmpeg is dynamically
  // linked and the libraries stay replaceable: a compatible build has to be
  // droppable in their place. A static link puts FFmpeg's code inside this
  // binary, where it cannot be replaced, and the licence position the engine
  // relies on stops holding.
  //
  // The check asks the running process where the code came from rather than
  // what the build system was asked for: an FFmpeg library has to be one of the
  // loaded modules. On a static link it is not - the code is in the executable.
  HMODULE modules[1024];
  DWORD needed = 0;
  ASSERT_NE(EnumProcessModules(GetCurrentProcess(), modules,
                               static_cast<DWORD>(sizeof(modules)), &needed),
            0)
      << "EnumProcessModules failed: " << GetLastError();

  constexpr std::wstring_view prefixes[] = {L"avcodec", L"avformat", L"avutil",
                                            L"avfilter", L"avdevice", L"swscale",
                                            L"swresample"};
  const DWORD count = needed / static_cast<DWORD>(sizeof(HMODULE));
  int ffmpeg_modules = 0;
  for (DWORD index = 0; index < count && index < 1024; ++index) {
    wchar_t path[MAX_PATH] = {};
    if (GetModuleFileNameW(modules[index], path, MAX_PATH) == 0) {
      continue;
    }
    const std::wstring_view full(path);
    const std::size_t slash = full.find_last_of(L"\\/");
    const std::wstring_view name =
        slash == std::wstring_view::npos ? full : full.substr(slash + 1);
    for (const std::wstring_view prefix : prefixes) {
      if (name.rfind(prefix, 0) == 0) {
        ++ffmpeg_modules;
        break;
      }
    }
  }
  EXPECT_GT(ffmpeg_modules, 0)
      << "no FFmpeg library is loaded as a module, so FFmpeg is inside the "
         "executable and cannot be replaced: the LGPL position the engine "
         "relies on needs the DLLs to travel separately";
}

}  // namespace
