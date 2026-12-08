// Windows Imaging Component parity tests (Windows only).
//
// WIC is the platform decoder the host uses on Windows, so the two decoders
// should agree on the same file. These cases decode the checked-in corpus
// through WIC from a memory stream, convert to 32bpp BGRA, and compare every
// opaque pixel against the canonical output of decode_bytes(). Pixels that
// are not fully opaque are skipped, so the comparison never depends on how
// either decoder rounds premultiplied colour.
//
// Only 8-bit, single frame, untagged corpus files are compared. 16-bit and
// ICC-tagged files are left out on purpose: WIC's scaling and colour
// management differ from the canonical rule in ways this test is not the
// place to pin down.
//
// The truncated PNG case at the end is not a parity comparison. The decode
// layer must refuse truncated input; WIC accepts that fixture on the Windows
// runners, because it decodes the rows that arrived instead of failing the
// image. That difference is recorded there, not asserted.
#include <windows.h>
#include <wincodec.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "../image_test_util.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/errors.hpp"

namespace {
using namespace qcore::image;
using namespace qcore::image::test;

// Files whose 8-bit samples both decoders must agree on exactly.
constexpr const char* kWicParityFiles[] = {
    "png_rgba8.png",
    "png_palette.png",
    "png_gray8.png",
    "tiff_rgb8.tif",
    "tiff_lzw.tif",
    "tiff_deflate.tif",
    "tiff_tiled.tif",
    "tiff_gray8.tif",
};

class com_apartment {
  public:
    com_apartment() : hr_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~com_apartment() {
        if (SUCCEEDED(hr_)) {
            CoUninitialize();
        }
    }
    // The apartment is uninitialised exactly once, so the holder is neither
    // copyable nor movable: a move would leave two objects that each look like
    // they own the same CoInitializeEx call.
    com_apartment(const com_apartment&) = delete;
    com_apartment& operator=(const com_apartment&) = delete;
    com_apartment(com_apartment&&) = delete;
    com_apartment& operator=(com_apartment&&) = delete;
    bool usable() const { return SUCCEEDED(hr_) || hr_ == RPC_E_CHANGED_MODE; }

  private:
    HRESULT hr_;
};

template <typename T>
void release(T*& pointer) {
    if (pointer != nullptr) {
        pointer->Release();
        pointer = nullptr;
    }
}

// Size of a decoded bitmap in pixels.
struct wic_size {
    UINT width = 0;
    UINT height = 0;
};

// Decodes an in-memory image with WIC into 32bpp BGRA, top-down, and returns
// false if any WIC step fails (a truncated or unsupported file fails here).
bool wic_decode_bgra(const std::vector<std::byte>& bytes, std::vector<std::uint8_t>& pixels,
                     wic_size& size) {
    if (bytes.empty()) {
        return false;
    }
    std::vector<BYTE> buffer(bytes.size());
    std::memcpy(buffer.data(), bytes.data(), bytes.size());

    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory)))) {
            break;
        }
        if (FAILED(factory->CreateStream(&stream))) {
            break;
        }
        if (FAILED(stream->InitializeFromMemory(buffer.data(), static_cast<DWORD>(buffer.size())))) {
            break;
        }
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand,
                                                    &decoder))) {
            break;
        }
        if (FAILED(decoder->GetFrame(0, &frame))) {
            break;
        }
        if (FAILED(factory->CreateFormatConverter(&converter))) {
            break;
        }
        if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                         nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            break;
        }
        if (FAILED(converter->GetSize(&size.width, &size.height))) {
            break;
        }
        pixels.assign(
            static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height) * 4U, 0U);
        if (FAILED(converter->CopyPixels(nullptr, size.width * 4U, static_cast<UINT>(pixels.size()),
                                         pixels.data()))) {
            break;
        }
        ok = true;
    } while (false);

    release(converter);
    release(frame);
    release(decoder);
    release(stream);
    release(factory);
    return ok;
}

// The canonical pixel is rgba16_unorm_premul, so for a fully opaque pixel the
// 8-bit sample is exactly channel16 / 257.
std::uint8_t straight8(const decoded_image& image, std::uint32_t x, std::uint32_t y, int channel) {
    return static_cast<std::uint8_t>(pixel_channel(image, x, y, channel) / 257U);
}
}  // namespace

TEST(ImageWic, EightBitFormatsMatchTheDecodeLayer) {
    com_apartment com;
    ASSERT_TRUE(com.usable());

    for (const char* file : kWicParityFiles) {
        SCOPED_TRACE(file);
        const std::vector<std::byte> bytes = read_file_bytes(corpus_path(file));
        ASSERT_FALSE(bytes.empty());

        const auto decoded = decode_bytes(bytes);
        ASSERT_TRUE(decoded.has_value()) << decoded.error().message;

        std::vector<std::uint8_t> bgra;
        wic_size wic;
        ASSERT_TRUE(wic_decode_bgra(bytes, bgra, wic))
            << "WIC could not decode a file the decode layer accepts";
        ASSERT_EQ(wic.width, decoded.value().width());
        ASSERT_EQ(wic.height, decoded.value().height());

        std::size_t compared = 0;
        for (std::uint32_t y = 0; y < decoded.value().height(); ++y) {
            for (std::uint32_t x = 0; x < decoded.value().width(); ++x) {
                if (pixel_channel(decoded.value(), x, y, 3) != 65535U) {
                    continue;
                }
                const std::size_t offset = (static_cast<std::size_t>(y) * wic.width + x) * 4U;
                EXPECT_EQ(bgra[offset + 0U], straight8(decoded.value(), x, y, 2));
                EXPECT_EQ(bgra[offset + 1U], straight8(decoded.value(), x, y, 1));
                EXPECT_EQ(bgra[offset + 2U], straight8(decoded.value(), x, y, 0));
                EXPECT_EQ(bgra[offset + 3U], 255U);
                ++compared;
            }
        }
        EXPECT_GT(compared, 0U) << "no opaque pixel was compared";
    }
}

// The one case here that is not a parity comparison. Our contract is that a
// truncated PNG is refused; WIC accepting the same bytes says nothing about
// whether we are right, so the test asserts our refusal and only checks that
// the WIC helper stays self-consistent whatever WIC decides.
TEST(ImageWic, TruncatedPngIsRefusedByTheDecodeLayer) {
    com_apartment com;
    ASSERT_TRUE(com.usable());

    const std::vector<std::byte> bytes = read_file_bytes(corpus_path("png_truncated.png"));
    ASSERT_FALSE(bytes.empty());

    const auto decoded = decode_bytes(bytes);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, errors::kImageTruncatedFile) << decoded.error().message;

    // WIC's tolerance of the truncated tail is not our expected behaviour, so
    // nothing here asserts that WIC refuses the file. If it does decode, the
    // helper must still return a buffer matching the size it reports, which is
    // the promise the parity test above relies on.
    std::vector<std::uint8_t> bgra;
    wic_size wic;
    if (wic_decode_bgra(bytes, bgra, wic)) {
        EXPECT_GT(wic.width, 0U);
        EXPECT_GT(wic.height, 0U);
        EXPECT_EQ(bgra.size(), static_cast<std::size_t>(wic.width) *
                                   static_cast<std::size_t>(wic.height) * 4U);
    }
}
