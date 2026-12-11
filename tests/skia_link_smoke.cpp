// Skia link smoke — Phase 1.5.
//
// This file has one job: make a CRT or _ITERATOR_DEBUG_LEVEL mismatch between
// this tree and a prebuilt Skia artifact fail in CI instead of on a developer's
// machine. It includes a real Skia header, creates a real SkSurface, draws,
// snapshots, and encodes a PNG (which pulls libpng and zlib through Skia), so
// the link exercises Skia's objects, the STL they were built against and the
// system libraries Skia was configured to use from vcpkg.
//
// It is built in every configuration in the matrix (see
// docs/build/configuration-matrix.md). Debug consumes skia-win-x64-debug, every
// other configuration consumes skia-win-x64-release; if the pair is wrong the
// linker reports LNK2038 (_ITERATOR_DEBUG_LEVEL / RuntimeLibrary mismatch) or
// the PNG signature check below fails at run time.
//
// It is not a gtest test on purpose: it adds no test case to the count gates,
// and a build that cannot link must fail the build step, not a test step.
//
// Exit codes: 0 the surface, the snapshot and the PNG all came out; 1 anything
// else, with the failing step named on stderr.

#include <cstdio>
#include <cstddef>

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"
#include "include/core/SkSurface.h"
#include "include/encode/SkPngEncoder.h"

namespace {

constexpr int kWidth = 64;
constexpr int kHeight = 64;

int fail(const char* step) {
  std::fprintf(stderr, "skia-link-smoke: FAILED at %s\n", step);
  return 1;
}

}  // namespace

int main() {
  sk_sp<SkSurface> surface =
      SkSurfaces::Raster(SkImageInfo::MakeN32Premul(kWidth, kHeight));
  if (!surface) {
    return fail("SkSurfaces::Raster");
  }

  SkCanvas* canvas = surface->getCanvas();
  if (canvas == nullptr) {
    return fail("SkSurface::getCanvas");
  }
  canvas->clear(SK_ColorBLACK);

  SkPaint paint;
  paint.setAntiAlias(true);
  paint.setColor(SK_ColorRED);
  canvas->drawRect(SkRect::MakeXYWH(8.0F, 8.0F, 48.0F, 48.0F), paint);

  sk_sp<SkImage> image = surface->makeImageSnapshot();
  if (!image) {
    return fail("SkSurface::makeImageSnapshot");
  }

  sk_sp<SkData> png = SkPngEncoder::Encode(nullptr, image.get(), SkPngEncoder::Options{});
  if (!png) {
    return fail("SkPngEncoder::Encode");
  }
  if (png->size() < 8U) {
    return fail("SkPngEncoder::Encode returned fewer than 8 bytes");
  }

  const auto* bytes = static_cast<const unsigned char*>(png->data());
  const bool is_png = bytes[0] == 0x89U && bytes[1] == 'P' && bytes[2] == 'N' &&
                      bytes[3] == 'G';
  if (!is_png) {
    return fail("encoded data does not carry the PNG signature");
  }

  std::printf("skia-link-smoke: OK (%dx%d raster surface, %zu-byte PNG)\n",
              kWidth, kHeight, static_cast<std::size_t>(png->size()));
  return 0;
}
