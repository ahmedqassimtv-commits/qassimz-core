#pragma once

#include <cstdio>
#include <functional>

#include "qcore/result.hpp"

namespace qassimz::worker {

// Opt-in diagnostic used against the staged executable before packaging.
// The normal worker launch does not load FFmpeg.
qcore::result<void> check_packaged_codec_runtime();

// REG-267: prints the compiled codec pin, one "<name> <sha256>" line per
// staged DLL. The packaging step compares it against what it staged, so an
// artifact that carries no pin, or a pin that disagrees with the package,
// cannot ship. Fails when this build carries no pin.
qcore::result<void> print_codec_pin(std::FILE* out);

// The modules are kept loaded for the duration of this synchronous callback.
// The names correspond to the opaque module handles, without SDK types.
struct codec_modules {
  void* avutil;
  void* swresample;
  void* avcodec;
  void* avformat;
  void* swscale;
};
qcore::result<void> with_packaged_codec_runtime(
    const std::function<qcore::result<void>(codec_modules)>& callable);

}  // namespace qassimz::worker
