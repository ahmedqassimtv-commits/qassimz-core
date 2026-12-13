// Portable tests for PSD & PSB layered read/write, Phases A-C (ORDER 56 Commit 4).
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/psd.hpp"

namespace {

using qcore::image::adjustment_layer_data;
using qcore::image::bit_depth;
using qcore::image::blend_mode;
using qcore::image::color_mode;
using qcore::image::decode_psd;
using qcore::image::encode_psd;
using qcore::image::format_id;
using qcore::image::image_document;
using qcore::image::layer;
using qcore::image::layer_effect;
using qcore::image::layer_kind;
using qcore::image::layer_mask;
using qcore::image::preserved_block;
using qcore::image::psd_encode_options;
using qcore::image::text_layer_data;

std::vector<std::uint8_t> load_fixture(const std::string& filename) {
  const std::filesystem::path p =
      std::filesystem::path(QASSIMZ_IMAGE_FIXTURES_DIR) / filename;
  std::ifstream in(p, std::ios::binary);
  EXPECT_TRUE(in.is_open()) << "failed to open fixture: " << p.string();
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

image_document make_layered_psd_doc(color_mode mode, bit_depth depth) {
  image_document doc;
  doc.width = 4;
  doc.height = 4;
  doc.mode = mode;
  doc.depth = depth;

  const std::uint32_t ch = qcore::image::channel_count_for(mode, true);
  const std::size_t sb = qcore::image::bytes_per_sample(depth);

  layer bg;
  bg.kind = layer_kind::raster;
  bg.name = "Base";
  bg.visible = true;
  bg.opacity = 200;
  bg.blend = blend_mode::normal;
  bg.width = 4;
  bg.height = 4;
  bg.channel_count = ch;
  if (depth == bit_depth::bits32) {
    bg.pixels.resize(std::size_t{4} * 4U * ch * sb);
    const float sample = 0.5F;
    for (std::size_t i = 0; i < std::size_t{4} * 4U * ch; ++i) {
      std::memcpy(bg.pixels.data() + i * 4U, &sample, sizeof(sample));
    }
  } else {
    bg.pixels.assign(std::size_t{4} * 4U * ch * sb, 0x55U);
  }
  bg.mask = layer_mask{0, 0, 4, 4, 255, true, false,
                       std::vector<std::uint8_t>(16U * sb, 0xCCU)};
  bg.effects.push_back(layer_effect{"lfx2", true, {1, 2, 3, 4}});
  bg.preserved_blocks.push_back(
      preserved_block{"SoLd", "psd_layer_block", {0xDE, 0xAD, 0xBE, 0xEF}});

  layer grp;
  grp.kind = layer_kind::group;
  grp.name = "Art";
  grp.blend = blend_mode::pass_through;

  layer txt;
  txt.kind = layer_kind::text;
  txt.name = "Headline";
  txt.text = text_layer_data{"QASSIMZ", "Inter", 18.0F, {255, 255, 255, 255}, {}};

  layer adj;
  adj.kind = layer_kind::adjustment;
  adj.name = "Curves";
  adj.adjustment = adjustment_layer_data{"curv", {10, 20, 30, 40}};

  grp.children.push_back(txt);
  grp.children.push_back(adj);

  doc.layers.push_back(bg);
  doc.layers.push_back(grp);
  doc.icc_profile = {0x00, 0x01, 0x02, 0x03};
  doc.add_preserved_block(
      preserved_block{"1045", "psd_resource", {7, 8, 9, 10}});
  doc.add_preserved_block(
      preserved_block{"Patt", "psd_global_block", {0xAA, 0xBB, 0xCC, 0xDD}});
  return doc;
}

TEST(ImagePsd, RoundTripPhasesAToCEditAndPreserveUnrepresentedBlocks) {
  auto doc = make_layered_psd_doc(color_mode::rgb, bit_depth::bits8);
  auto enc = encode_psd(doc, psd_encode_options{false});
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();

  auto opened = decode_psd(enc.value());
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_EQ(opened.value().source_format, format_id::psd);
  EXPECT_EQ(opened.value().total_layer_count(), 4U);

  // Edit one layer property, save, reopen, and verify every layer + preserved
  // block stays intact (ORDER 56 §5).
  auto edited = std::move(opened).take_value();
  auto* base = edited.find_layer_by_name("Base");
  ASSERT_NE(base, nullptr);
  base->opacity = 123;
  base->blend = blend_mode::multiply;
  base->visible = false;

  auto enc2 = encode_psd(edited, psd_encode_options{false});
  ASSERT_TRUE(enc2.has_value());
  auto reopened = decode_psd(enc2.value());
  ASSERT_TRUE(reopened.has_value());

  const auto* base2 = reopened.value().find_layer_by_name("Base");
  ASSERT_NE(base2, nullptr);
  EXPECT_EQ(base2->opacity, 123U);
  EXPECT_EQ(base2->blend, blend_mode::multiply);
  EXPECT_FALSE(base2->visible);
  ASSERT_TRUE(base2->mask.has_value());
  if (base2->mask.has_value()) { EXPECT_EQ(base2->mask->pixels.size(), 16U); }
  ASSERT_EQ(base2->effects.size(), 1U);
  EXPECT_EQ(base2->effects[0].kind, "lfx2");
  ASSERT_EQ(base2->preserved_blocks.size(), 1U);
  EXPECT_EQ(base2->preserved_blocks[0].tag, "SoLd");
  EXPECT_EQ(base2->preserved_blocks[0].bytes,
            (std::vector<std::uint8_t>{0xDE, 0xAD, 0xBE, 0xEF}));

  const auto* txt2 = reopened.value().find_layer_by_name("Headline");
  ASSERT_NE(txt2, nullptr);
  EXPECT_EQ(txt2->kind, layer_kind::text);
  ASSERT_TRUE(txt2->text.has_value());
  if (txt2->text.has_value()) { EXPECT_EQ(txt2->text->text, "QASSIMZ"); }

  const auto* adj2 = reopened.value().find_layer_by_name("Curves");
  ASSERT_NE(adj2, nullptr);
  EXPECT_EQ(adj2->kind, layer_kind::adjustment);
  ASSERT_TRUE(adj2->adjustment.has_value());
  if (adj2->adjustment.has_value()) { EXPECT_EQ(adj2->adjustment->kind, "curv"); }
  EXPECT_EQ(reopened.value().icc_profile, doc.icc_profile);
  EXPECT_EQ(reopened.value().preserved_blocks.size(), 2U);
}

TEST(ImagePsd, SupportsPsb64BitAndAllColorModesAndBitDepths) {
  for (const auto mode :
       {color_mode::grayscale, color_mode::rgb, color_mode::cmyk, color_mode::lab}) {
    for (const auto depth :
         {bit_depth::bits8, bit_depth::bits16, bit_depth::bits32}) {
      auto doc = make_layered_psd_doc(mode, depth);
      auto enc = encode_psd(doc, psd_encode_options{true});
      ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
      auto dec = decode_psd(enc.value());
      ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
      EXPECT_EQ(dec.value().source_format, format_id::psb);
      EXPECT_EQ(dec.value().mode, mode);
      EXPECT_EQ(dec.value().depth, depth);
      EXPECT_EQ(dec.value().total_layer_count(), 4U);
      if (depth == bit_depth::bits32) {
        const auto* base = dec.value().find_layer_by_name("Base");
        ASSERT_NE(base, nullptr);
        ASSERT_GE(base->pixels.size(), 4U);
        float sample = 0.0F;
        std::memcpy(&sample, base->pixels.data(), sizeof(sample));
        EXPECT_NEAR(sample, 0.5F, 1e-6F);
      }
    }
  }
}

TEST(ImagePsd, RejectsInvalidSignature) {
  const std::vector<std::uint8_t> bad = {'N', 'O', 'P', 'E'};
  auto res = decode_psd(bad);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::image::errors::kBadFormat);
}

TEST(ImagePsd, RealFixtureGroupsAndMasksAndAdjustmentsAndText) {
  // 1. Groups fixture (Agamnentzar/ag-psd group-blend/src.psd)
  {
    const auto bytes = load_fixture("psd_groups.psd");
    auto res = decode_psd(bytes);
    ASSERT_TRUE(res.has_value()) << res.error().to_string();
    const auto& doc = res.value();
    EXPECT_EQ(doc.width, 200U);
    EXPECT_EQ(doc.height, 200U);
    EXPECT_EQ(doc.mode, color_mode::rgb);
    EXPECT_EQ(doc.depth, bit_depth::bits8);
    EXPECT_EQ(doc.total_layer_count(), 4U);
    ASSERT_EQ(doc.layers.size(), 2U);
    EXPECT_EQ(doc.layers[0].name, "Group 1");
    EXPECT_EQ(doc.layers[0].kind, layer_kind::group);
    EXPECT_EQ(doc.layers[0].blend, blend_mode::pass_through);
    ASSERT_EQ(doc.layers[0].children.size(), 1U);
    EXPECT_EQ(doc.layers[0].children[0].name, "Layer 1");
    EXPECT_TRUE(doc.layers[0].children[0].visible);
    EXPECT_EQ(doc.layers[0].children[0].opacity, 255U);
    EXPECT_EQ(doc.layers[1].name, "Group 2");
    EXPECT_EQ(doc.layers[1].kind, layer_kind::group);
    EXPECT_EQ(doc.layers[1].blend, blend_mode::multiply);
    ASSERT_EQ(doc.layers[1].children.size(), 1U);
    EXPECT_EQ(doc.layers[1].children[0].name, "Layer 2");
  }

  // 2. Masks fixture (Agamnentzar/ag-psd masks/src.psd)
  {
    const auto bytes = load_fixture("psd_mask.psd");
    auto res = decode_psd(bytes);
    ASSERT_TRUE(res.has_value()) << res.error().to_string();
    const auto& doc = res.value();
    EXPECT_EQ(doc.total_layer_count(), 3U);
    const auto* bc = doc.find_layer_by_name("Brightness/Contrast 1");
    ASSERT_NE(bc, nullptr);
    EXPECT_TRUE(bc->mask.has_value());
    EXPECT_TRUE(bc->adjustment.has_value());
    const auto* exp = doc.find_layer_by_name("Exposure 1");
    ASSERT_NE(exp, nullptr);
    EXPECT_TRUE(exp->mask.has_value());
  }

  // 3. Adjustments fixture (Agamnentzar/ag-psd adjustments/src.psd)
  {
    const auto bytes = load_fixture("psd_adjustment.psd");
    auto res = decode_psd(bytes);
    ASSERT_TRUE(res.has_value()) << res.error().to_string();
    const auto& doc = res.value();
    EXPECT_EQ(doc.total_layer_count(), 17U);
    const auto* curves = doc.find_layer_by_name("Curves 1");
    ASSERT_NE(curves, nullptr);
    EXPECT_EQ(curves->kind, layer_kind::adjustment);
    EXPECT_TRUE(curves->adjustment.has_value());
    const auto* levels = doc.find_layer_by_name("Levels 1");
    ASSERT_NE(levels, nullptr);
    EXPECT_EQ(levels->kind, layer_kind::adjustment);
  }

  // 4. Text fixture (Agamnentzar/ag-psd text/src.psd)
  {
    const auto bytes = load_fixture("psd_text.psd");
    auto res = decode_psd(bytes);
    ASSERT_TRUE(res.has_value()) << res.error().to_string();
    const auto& doc = res.value();
    EXPECT_EQ(doc.total_layer_count(), 1U);
    const auto* txt = doc.find_layer_by_name("TEST");
    ASSERT_NE(txt, nullptr);
    EXPECT_EQ(txt->kind, layer_kind::text);
    EXPECT_TRUE(txt->text.has_value());
  }
}

TEST(ImagePsd, RealFixtureFloat32AndCmyk16AndLabAndPsb64) {
  // 1. Real 32-bit IEEE-754 float RGB PSD (storytold/photocraft-corpus rgb32)
  {
    const auto bytes = load_fixture("psd_float32.psd");
    auto res = decode_psd(bytes);
    ASSERT_TRUE(res.has_value()) << res.error().to_string();
    const auto& doc = res.value();
    EXPECT_EQ(doc.width, 96U);
    EXPECT_EQ(doc.height, 96U);
    EXPECT_EQ(doc.mode, color_mode::rgb);
    EXPECT_EQ(doc.depth, bit_depth::bits32);
    EXPECT_EQ(doc.total_layer_count(), 2U);
    const auto* bg = doc.find_layer_by_name("Background");
    ASSERT_NE(bg, nullptr);
    ASSERT_EQ(bg->pixels.size(), std::size_t{96} * 96U * 3U * 4U);
    float r0 = -1.0F;
    float g0 = -1.0F;
    float b0 = -1.0F;
    std::memcpy(&r0, bg->pixels.data() + 0U, sizeof(float));
    std::memcpy(&g0, bg->pixels.data() + 4U, sizeof(float));
    std::memcpy(&b0, bg->pixels.data() + 8U, sizeof(float));
    EXPECT_TRUE(std::isfinite(r0));
    EXPECT_TRUE(std::isfinite(g0));
    EXPECT_TRUE(std::isfinite(b0));
    EXPECT_NEAR(r0, 1.0F, 1e-4F);
    EXPECT_NEAR(g0, 0.0F, 1e-4F);
    EXPECT_NEAR(b0, 0.0F, 1e-4F);
  }

  // 2. Real 16-bit CMYK PSD (storytold/photocraft-corpus cmyk16/levels.psd)
  {
    const auto bytes = load_fixture("psd_cmyk16_levels.psd");
    auto res = decode_psd(bytes);
    ASSERT_TRUE(res.has_value()) << res.error().to_string();
    const auto& doc = res.value();
    EXPECT_EQ(doc.width, 96U);
    EXPECT_EQ(doc.height, 96U);
    EXPECT_EQ(doc.mode, color_mode::cmyk);
    EXPECT_EQ(doc.depth, bit_depth::bits16);
    EXPECT_EQ(doc.total_layer_count(), 2U);
    EXPECT_NE(doc.find_layer_by_name("Background"), nullptr);
    const auto* lv = doc.find_layer_by_name("levels");
    ASSERT_NE(lv, nullptr);
    EXPECT_EQ(lv->kind, layer_kind::adjustment);
    EXPECT_TRUE(lv->mask.has_value());
  }

  // 3. Real 8-bit CMYK and 8-bit Lab PSDs (storytold/photocraft-corpus)
  {
    const auto cmyk8 = load_fixture("psd_cmyk8_levels.psd");
    auto r1 = decode_psd(cmyk8);
    ASSERT_TRUE(r1.has_value()) << r1.error().to_string();
    EXPECT_EQ(r1.value().mode, color_mode::cmyk);
    EXPECT_EQ(r1.value().depth, bit_depth::bits8);
    EXPECT_EQ(r1.value().total_layer_count(), 2U);

    const auto lab8 = load_fixture("psd_lab8_levels.psd");
    auto r2 = decode_psd(lab8);
    ASSERT_TRUE(r2.has_value()) << r2.error().to_string();
    EXPECT_EQ(r2.value().mode, color_mode::lab);
    EXPECT_EQ(r2.value().depth, bit_depth::bits8);
    EXPECT_EQ(r2.value().total_layer_count(), 2U);
  }

  // 4. Real 64-bit PSB (Agamnentzar/ag-psd psb2/src.psb)
  {
    const auto bytes = load_fixture("psb_64bit.psb");
    auto res = decode_psd(bytes);
    ASSERT_TRUE(res.has_value()) << res.error().to_string();
    const auto& doc = res.value();
    EXPECT_EQ(doc.source_format, format_id::psb);
    EXPECT_EQ(doc.width, 413U);
    EXPECT_EQ(doc.height, 413U);
    EXPECT_EQ(doc.total_layer_count(), 2U);
    EXPECT_NE(doc.find_layer_by_name("Rectangle 1"), nullptr);
    EXPECT_NE(doc.find_layer_by_name("Layer 1"), nullptr);
  }
}

TEST(ImagePsd, FlattenedPsdReadsSection5AndExportWritesRealComposite) {
  // Build a layered RGB 8-bit document with a bright red opaque layer, encode it,
  // then strip Section 4 (Layer & Mask Info) to simulate a flattened PSD.
  // Decoding the stripped file must read our real Section 5 composite into a
  // single "Background" layer with non-zero red pixels (Items 5 & 6).
  image_document doc;
  doc.width = 4;
  doc.height = 4;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;

  layer red;
  red.kind = layer_kind::raster;
  red.name = "Red";
  red.width = 4;
  red.height = 4;
  red.channel_count = 4;
  red.pixels.resize(std::size_t{4} * 4U * 4U);
  for (std::size_t i = 0; i < 16U; ++i) {
    red.pixels[i * 4U + 0U] = 220U;
    red.pixels[i * 4U + 1U] = 30U;
    red.pixels[i * 4U + 2U] = 10U;
    red.pixels[i * 4U + 3U] = 255U;
  }
  doc.layers.push_back(red);

  auto enc = encode_psd(doc, psd_encode_options{false});
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
  const auto& psd = enc.value();

  // Locate Section 4 offset: header (26) + color mode (4+len) + image resources (4+len).
  auto rd32 = [&](std::size_t off) -> std::uint32_t {
    return (static_cast<std::uint32_t>(psd[off]) << 24U) |
           (static_cast<std::uint32_t>(psd[off + 1U]) << 16U) |
           (static_cast<std::uint32_t>(psd[off + 2U]) << 8U) |
           static_cast<std::uint32_t>(psd[off + 3U]);
  };
  std::size_t pos = 26U;
  pos += 4U + rd32(pos);  // Color Mode Data
  pos += 4U + rd32(pos);  // Image Resources
  const std::size_t sec4_off = pos;
  const std::uint32_t sec4_len = rd32(sec4_off);
  const std::size_t sec5_off = sec4_off + 4U + sec4_len;
  ASSERT_LT(sec5_off, psd.size());

  // Reconstruct flattened PSD: everything before Section 4 + 4 zero bytes + Section 5.
  std::vector<std::uint8_t> flattened;
  flattened.insert(flattened.end(), psd.begin(),
                   psd.begin() + static_cast<std::ptrdiff_t>(sec4_off));
  flattened.insert(flattened.end(), {0U, 0U, 0U, 0U});
  flattened.insert(flattened.end(),
                   psd.begin() + static_cast<std::ptrdiff_t>(sec5_off),
                   psd.end());

  auto dec = decode_psd(flattened);
  ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
  ASSERT_EQ(dec.value().layers.size(), 1U);
  const auto& bg = dec.value().layers[0];
  EXPECT_EQ(bg.name, "Background");
  ASSERT_GE(bg.pixels.size(), 3U);
  EXPECT_EQ(bg.pixels[0], 220U);
  EXPECT_EQ(bg.pixels[1], 30U);
  EXPECT_EQ(bg.pixels[2], 10U);
}

}  // namespace

// Catches: 32-bit float PSD samples being byte-swapped twice. decode_psd
// already converts a 32f plane from big-endian to host order
// (convert_plane_be32_to_host_float, psd.cpp:357/1128/1164), and
// float_document_to_straight then marks the document's samples big-endian
// because the source is PSD (decode.cpp:704) and swaps them again - so the
// floats that reach the pixel buffer are not the ones the file holds.
//
// The assertion is on the values, not on the call returning: the layer-level
// test above already establishes that this fixture's first Background pixel is
// r=1.0, g=0.0, b=0.0 in the decoded document, so the same pixel must survive
// the straightening path as (65535, 0, 0) in rgba16.
TEST(ImagePsd, Float32SamplesSurviveTheStraighteningPath) {
  const auto bytes = load_fixture("psd_float32.psd");
  std::vector<std::byte> data(bytes.size());
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    data[i] = static_cast<std::byte>(bytes[i]);
  }
  const auto decoded = qcore::image::decode_bytes(data);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().to_string();
  EXPECT_EQ(decoded.value().width(), 96U);
  EXPECT_EQ(decoded.value().height(), 96U);

  const qcore::image::pixel_buffer& pixels = decoded.value().pixels();
  ASSERT_GE(pixels.size_bytes(), std::size_t{4} * 2U);
  const std::span<const std::byte> raw = pixels.bytes();
  std::uint16_t channel[4] = {0, 0, 0, 0};
  for (std::size_t i = 0; i < 4; ++i) {
    std::memcpy(&channel[i], raw.data() + i * sizeof(std::uint16_t),
                sizeof(std::uint16_t));
  }
  // The values, not the shape: a double swap turns 1.0f into a subnormal or a
  // NaN and the conversion clamps it, so the red channel collapses to 0 and
  // the green or blue channel picks up something that was never in the file.
  EXPECT_EQ(channel[0], 65535);
  EXPECT_EQ(channel[1], 0);
  EXPECT_EQ(channel[2], 0);
  EXPECT_EQ(channel[3], 65535);
}

// The 16-bit sibling of the case above, and it exists because the two paths
// hold opposite byte-order facts. psd.cpp hands over 16-bit planes in file byte
// order and never converts them - only `sample_bytes == 4U` is converted
// (psd.cpp:356/1127/1163) - so flatten_document's big-endian flag
// (decode.cpp:643) is correct for a 16-bit PSD and has to stay set. Nothing
// asserted the values coming out of that path, so the flag could have been
// dropped on the way past the 32-bit fix and every existing test would still
// have passed.
//
// The fixture is a real 96x96 16-bit RGB PSD written by Photoshop with no
// layer records, only the merged image, so decode_bytes returns that merged
// data through the synthetic Background layer (psd.cpp:1170-1190). The samples
// asserted below are the ones the file holds, read with a parser written from
// the PSD specification rather than from this decoder: the image data is
// uncompressed, three planes of big-endian uint16, and the file is exactly
// 26 + color mode data + image resources + layer and mask info + 2 + 3*96*96*2
// bytes, which is 80540.
TEST(ImagePsd, Bits16SamplesSurviveTheStraighteningPath) {
  const auto bytes = load_fixture("psd_rgb16_baseline.psd");
  std::vector<std::byte> data(bytes.size());
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    data[i] = static_cast<std::byte>(bytes[i]);
  }
  const auto decoded = qcore::image::decode_bytes(data);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().to_string();
  EXPECT_EQ(decoded.value().width(), 96U);
  EXPECT_EQ(decoded.value().height(), 96U);

  const qcore::image::pixel_buffer& pixels = decoded.value().pixels();
  ASSERT_EQ(pixels.size_bytes(), std::size_t{96} * 96U * 4U * 2U);
  const std::span<const std::byte> raw = pixels.bytes();

  // A pixel index and the four 16-bit channels the file holds there. The top
  // rows are a hue sweep and the bottom a grey ramp; 4607 is mid-ramp grey and
  // 9215 is the last pixel. A byte swap would leave 65535 and 0 alone and move
  // every other value, so the mixed pixels are the ones that decide this.
  struct expected_pixel {
    std::size_t index;
    std::uint16_t r;
    std::uint16_t g;
    std::uint16_t b;
    std::uint16_t a;
  };
  const expected_pixel expected[] = {
      {0U, 65535U, 0U, 0U, 65535U},
      {1U, 65535U, 2314U, 0U, 65535U},
      {2U, 65535U, 5398U, 0U, 65535U},
      {95U, 65535U, 0U, 2314U, 65535U},
      {4607U, 65277U, 65277U, 65277U, 65535U},
      {9215U, 65535U, 65535U, 65535U, 65535U},
  };
  for (const expected_pixel& want : expected) {
    const std::size_t at = want.index * 4U * sizeof(std::uint16_t);
    std::uint16_t got[4] = {0, 0, 0, 0};
    std::memcpy(got, raw.data() + at, sizeof(got));
    EXPECT_EQ(got[0], want.r) << "pixel " << want.index << " red";
    EXPECT_EQ(got[1], want.g) << "pixel " << want.index << " green";
    EXPECT_EQ(got[2], want.b) << "pixel " << want.index << " blue";
    EXPECT_EQ(got[3], want.a) << "pixel " << want.index << " alpha";
  }
}
