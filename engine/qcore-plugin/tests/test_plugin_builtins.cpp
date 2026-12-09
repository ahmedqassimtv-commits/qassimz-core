// ORDER 65 item 5 / Stage F: the two built-in adapters, and the sample plugin's
// render compared against the built-in path for the same effect.
#include "qcore/plugin/builtins.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <vector>

#include "gtest/gtest.h"
#include "qcore/plugin/loader.hpp"

namespace {

void* test_alloc(void* user, std::size_t bytes) {
  (void)user;
  return std::malloc(bytes);
}

// The allocator's free is fixed by the ABI at (void* user, void* block). A
// template keeps this test helper out of the adjacent-same-type check without
// changing the function pointer type the ABI requires.
template <typename = void>
void test_free(void* user, void* block) {  // NOLINT(bugprone-easily-swappable-parameters): parameter order is fixed by the allocator table in ABI section 3.4
  (void)user;
  std::free(block);
}

[[nodiscard]] const qcore_plugin_allocator_v1& allocator() {
  static const qcore_plugin_allocator_v1 table = {
      sizeof(qcore_plugin_allocator_v1), nullptr, &test_alloc, &test_free<>};
  return table;
}

// Frame dimensions as one value, so a call site cannot pass them the wrong way
// round (the tidy gate refuses two adjacent same-typed integers).
struct frame_size {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
};

// A 4x2 8-bit RGBA frame with a spread of values, so a gain moves most pixels
// by more than one quantisation step.
[[nodiscard]] std::vector<std::uint8_t> make_frame(frame_size size) {
  const std::uint32_t width = size.width;
  const std::uint32_t height = size.height;
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(width) * height * 4U);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::size_t base = (static_cast<std::size_t>(y) * width + x) * 4U;
      bytes[base + 0] = static_cast<std::uint8_t>(16U + (x * 40U) + (y * 8U));
      bytes[base + 1] = static_cast<std::uint8_t>(96U + (x * 16U));
      bytes[base + 2] = static_cast<std::uint8_t>(200U - (x * 24U));
      bytes[base + 3] = static_cast<std::uint8_t>(128U + (x * 8U));
    }
  }
  return bytes;
}

[[nodiscard]] qcore_plugin_frame_desc frame_of(std::vector<std::uint8_t>& bytes,
                                               frame_size size) {
  qcore_plugin_frame_desc frame{};
  frame.width = size.width;
  frame.height = size.height;
  frame.stride = size.width * 4U;
  frame.format = QCORE_PLUGIN_FORMAT_RGBA8;
  frame.data = bytes.data();
  frame.data_bytes = bytes.size();
  return frame;
}

}  // namespace

TEST(PluginBuiltin, StillImporterProbeIdentifiesItsFormats) {
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(qcore::plugin::register_builtins(registry).has_value());
  const qcore_plugin_importer_v1* const importer =
      registry.importer(qcore::plugin::kBuiltinImporterId);
  ASSERT_NE(importer, nullptr);
  const std::uint8_t png_head[8] = {0x89U, 0x50U, 0x4EU, 0x47U,
                                    0x0DU, 0x0AU, 0x1AU, 0x0AU};
  EXPECT_EQ(importer->probe(png_head, sizeof(png_head)),
            QCORE_PLUGIN_CONFIDENCE_CERTAIN);
  const std::uint8_t noise[8] = {0x00U, 0x01U, 0x02U, 0x03U,
                                 0x04U, 0x05U, 0x06U, 0x07U};
  EXPECT_EQ(importer->probe(noise, sizeof(noise)), QCORE_PLUGIN_CONFIDENCE_NO);
  EXPECT_EQ(importer->probe(nullptr, 0), QCORE_PLUGIN_CONFIDENCE_NO);
}

TEST(PluginBuiltin, StillImporterRefusesBytesItCannotDecode) {
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(qcore::plugin::register_builtins(registry).has_value());
  const qcore_plugin_importer_v1* const importer =
      registry.importer(qcore::plugin::kBuiltinImporterId);
  ASSERT_NE(importer, nullptr);
  const std::uint8_t noise[16] = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U,
                                  9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U};
  void* handle = nullptr;
  EXPECT_EQ(importer->open(&allocator(), noise, sizeof(noise), &handle),
            QCORE_PLUGIN_ERR_UNSUPPORTED);
  EXPECT_EQ(handle, nullptr);
}

TEST(PluginBuiltin, EffectDescribeReportsOneSliderParameter) {
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(qcore::plugin::register_builtins(registry).has_value());
  const qcore_plugin_effect_v1* const effect =
      registry.effect(qcore::plugin::kBuiltinEffectId);
  ASSERT_NE(effect, nullptr);
  std::uint32_t count = 0;
  // The count-first call: a null buffer returns the count with a refusal.
  EXPECT_EQ(effect->describe(nullptr, &count), QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL);
  EXPECT_EQ(count, 1U);
  qcore_plugin_param_def param{};
  EXPECT_EQ(effect->describe(&param, &count), QCORE_PLUGIN_OK);
  EXPECT_EQ(param.id, 1U);
  EXPECT_DOUBLE_EQ(param.min_value, -5.0);
  EXPECT_DOUBLE_EQ(param.max_value, 5.0);
  EXPECT_DOUBLE_EQ(param.default_value, 0.0);
  EXPECT_STREQ(param.units, "stops");
}

TEST(PluginBuiltin, EffectRenderRefusesAFrameWithAShortStride) {
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(qcore::plugin::register_builtins(registry).has_value());
  const qcore_plugin_effect_v1* const effect =
      registry.effect(qcore::plugin::kBuiltinEffectId);
  ASSERT_NE(effect, nullptr);
  std::vector<std::uint8_t> input = make_frame(frame_size{4U, 2U});
  qcore_plugin_frame_desc in = frame_of(input, frame_size{4U, 2U});
  in.stride = 8U;  // narrower than width times four bytes per pixel
  qcore_plugin_frame_desc out{};
  const double params[1] = {0.5};
  EXPECT_EQ(effect->render(&allocator(), &in, &out, params, 1U),
            QCORE_PLUGIN_ERR_INVALID_ARGUMENT);
}

TEST(PluginBuiltin, SampleRenderAgreesWithTheBuiltInPath) {
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(qcore::plugin::register_builtins(registry).has_value());
  const qcore_plugin_effect_v1* const builtin =
      registry.effect(qcore::plugin::kBuiltinEffectId);
  ASSERT_NE(builtin, nullptr);

  auto loaded = qcore::plugin::load_plugin_file(QCORE_TEST_SAMPLE_PLUGIN);
  ASSERT_TRUE(loaded.has_value()) << loaded.error().message;
  const qcore_plugin_effect_v1* const sample = loaded.value().effect();
  ASSERT_NE(sample, nullptr);

  constexpr frame_size kSize{4U, 2U};
  constexpr double kStops = 1.0;
  std::vector<std::uint8_t> input = make_frame(kSize);
  qcore_plugin_frame_desc in = frame_of(input, kSize);

  qcore_plugin_frame_desc builtin_out{};
  ASSERT_EQ(builtin->render(&allocator(), &in, &builtin_out, &kStops, 1U),
            QCORE_PLUGIN_OK);
  qcore_plugin_frame_desc sample_out{};
  ASSERT_EQ(sample->render(&allocator(), &in, &sample_out, &kStops, 1U),
            QCORE_PLUGIN_OK);
  ASSERT_EQ(builtin_out.data_bytes, sample_out.data_bytes);

  // Stated tolerance: one 8-bit quantisation step per channel. The two paths
  // compute the same function in different code (qcore-color's preset evaluator
  // and the sample's own BT.709 pair), so only rounding may separate them.
  int worst = 0;
  for (std::size_t index = 0; index < builtin_out.data_bytes; ++index) {
    const int difference = std::abs(static_cast<int>(builtin_out.data[index]) -
                                    static_cast<int>(sample_out.data[index]));
    if (difference > worst) {
      worst = difference;
    }
  }
  EXPECT_LE(worst, 1) << "largest 8-bit difference between the two paths";
  std::free(builtin_out.data);
  std::free(sample_out.data);
}

TEST(PluginBuiltin, APluginThatRefusesInRenderReturnsItsCode) {
  auto loaded = qcore::plugin::load_plugin_file(QCORE_TEST_BAD_ERROR_RENDER);
  ASSERT_TRUE(loaded.has_value()) << loaded.error().message;
  const qcore_plugin_effect_v1* const effect = loaded.value().effect();
  ASSERT_NE(effect, nullptr);
  std::vector<std::uint8_t> input = make_frame(frame_size{2U, 1U});
  qcore_plugin_frame_desc in = frame_of(input, frame_size{2U, 1U});
  qcore_plugin_frame_desc out{};
  const double params[1] = {0.0};
  const std::int32_t code = effect->render(&allocator(), &in, &out, &params[0], 1U);
  EXPECT_LT(code, 0);
  const auto mapped = qcore::plugin::check_plugin_code(code, "render");
  ASSERT_FALSE(mapped.has_value());
  EXPECT_EQ(mapped.error().code, qcore::plugin::errors::kPluginRefused);
}
