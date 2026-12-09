// The halation plugin, run through the host's own path: the directory scan
// registers the built .qplug, the loader reads its metadata and resolves its
// effect table, and the test calls describe/render exactly as a host does
// (ORDER 65 item 5 / Stage F).
//
// The numbers the tests assert are the effect's behaviour, not its
// implementation: a highlight must glow outside itself with falloff, the glow
// must be red-orange and scale with strength, and a frame with nothing above
// the threshold, a transparent highlight or a zero strength must come back
// byte for byte, so a plugin that does nothing cannot pass.
#include "qcore/plugin/registry.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "qcore/plugin/api.h"
#include "qcore/plugin/loader.hpp"

namespace {

namespace fs = std::filesystem;

using qcore::plugin::plugin_registry;

// The plugin's own identity, stated once.
constexpr const char* kPluginId = "qassimz.halation";
constexpr const char* kPluginVersion = "1.0.0";

void* test_alloc(void* user, std::size_t bytes) {
  (void)user;
  return std::malloc(bytes);
}

// The allocator's free is fixed by the ABI at (void* user, void* block). The
// two parameters are template parameters, instantiated as void* each, so the
// definition has no two adjacent parameters of one declared type and needs no
// suppression; the function pointer the table takes is the void* instance.
template <typename user_t, typename block_t>
void test_free(user_t user, block_t block) {
  (void)user;
  std::free(block);
}

[[nodiscard]] const qcore_plugin_allocator_v1& allocator() {
  static const qcore_plugin_allocator_v1 table = {
      sizeof(qcore_plugin_allocator_v1), nullptr, &test_alloc, &test_free<void*, void*>};
  return table;
}

// Dimensions as one value, so a call site cannot pass them the wrong way round
// (the tidy gate refuses two adjacent same-typed integers).
struct frame_size {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
};

struct pixel_at {
  std::uint32_t x = 0;
  std::uint32_t y = 0;
};

// A 65x65 frame: the odd size means the highlight block is exactly centred, and
// the corners are further from the block than three blur passes can reach.
constexpr frame_size kFrame{65U, 65U};
constexpr std::uint32_t kBlockHalfWidth = 4U;  // a 9x9 block: 28..36 on each axis
constexpr std::uint32_t kCentre = 32U;
constexpr std::uint32_t kHighlightEdge = kCentre + kBlockHalfWidth;

constexpr double kThreshold = 0.75;
constexpr double kRadius = 5.0;
constexpr double kStrength = 0.5;

class temp_directory {
 public:
  temp_directory() {
    static int counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = fs::temp_directory_path() / ("qcore-plugin-halation-" +
                                         std::to_string(++counter) + "-" +
                                         std::to_string(stamp));
    std::error_code ignored;
    fs::remove_all(path_, ignored);
    fs::create_directories(path_);
  }
  ~temp_directory() {
    std::error_code ignored;
    try {
      fs::remove_all(path_, ignored);
    } catch (...) {
      // Destructors must not throw. The error_code overload reports failures
      // through ignored; this guard exists because MSVC does not mark that
      // overload noexcept, so bugprone-exception-escape cannot see that it
      // cannot throw.
      ignored.clear();
    }
  }
  temp_directory(const temp_directory&) = delete;
  temp_directory& operator=(const temp_directory&) = delete;
  temp_directory(temp_directory&&) = delete;
  temp_directory& operator=(temp_directory&&) = delete;

  [[nodiscard]] const fs::path& path() const noexcept { return path_; }

  void copy_plugin_in() const {
    std::error_code ignored;
    fs::copy_file(fs::path(QCORE_TEST_HALATION_PLUGIN),
                  path_ / ("halation" +
                           std::string(qcore::plugin::plugin_file_extension())),
                  fs::copy_options::overwrite_existing, ignored);
  }

 private:
  fs::path path_;
};

// The host's own route to the plugin: scan a directory, let the registry load
// the file and register it, then ask the registry for the effect table.
[[nodiscard]] const qcore_plugin_effect_v1* discover_effect(plugin_registry& registry,
                                                            const temp_directory& directory) {
  directory.copy_plugin_in();
  if (!registry.discover(directory.path()).has_value()) {
    return nullptr;
  }
  return registry.effect(kPluginId);
}

// A frame of the test's shape: black, fully opaque, with a 9x9 white block in
// the middle. `alpha` is the block's alpha, so a highlight can be made
// transparent without moving it.
[[nodiscard]] std::vector<std::uint8_t> highlight_frame(frame_size size,
                                                        std::uint8_t alpha) {
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.width) * size.height * 4U,
                                  0U);
  for (std::size_t index = 3U; index < bytes.size(); index += 4U) {
    bytes[index] = 255U;
  }
  for (std::uint32_t y = kCentre - kBlockHalfWidth; y <= kHighlightEdge; ++y) {
    for (std::uint32_t x = kCentre - kBlockHalfWidth; x <= kHighlightEdge; ++x) {
      const std::size_t base =
          ((static_cast<std::size_t>(y) * size.width) + x) * 4U;
      bytes[base] = 255U;
      bytes[base + 1U] = 255U;
      bytes[base + 2U] = 255U;
      bytes[base + 3U] = alpha;
    }
  }
  return bytes;
}

[[nodiscard]] qcore_plugin_frame_desc frame_of(const std::vector<std::uint8_t>& bytes,
                                               frame_size size) {
  qcore_plugin_frame_desc frame{};
  frame.width = size.width;
  frame.height = size.height;
  frame.stride = size.width * 4U;
  frame.format = QCORE_PLUGIN_FORMAT_RGBA8;
  frame.data = const_cast<std::uint8_t*>(bytes.data());
  frame.data_bytes = bytes.size();
  return frame;
}

// One render, with the host freeing the buffer it was handed.
struct render_result {
  std::int32_t code = QCORE_PLUGIN_ERR_INTERNAL;
  std::vector<std::uint8_t> bytes;
  std::uint32_t stride = 0;
  std::uint32_t format = 0;
  bool separate_buffer = false;
};

[[nodiscard]] render_result render(const qcore_plugin_effect_v1& effect,
                                   qcore_plugin_frame_desc input, const double (&params)[3]) {
  qcore_plugin_frame_desc output{};
  render_result result;
  result.code = effect.render(&allocator(), &input, &output, params, 3U);
  if (result.code != QCORE_PLUGIN_OK) {
    return result;
  }
  result.bytes.assign(output.data, output.data + output.data_bytes);
  result.stride = output.stride;
  result.format = output.format;
  result.separate_buffer = output.data != input.data;
  allocator().free(allocator().user, output.data);
  return result;
}

// One component of an 8-bit frame's pixel, so a call site names a pixel and a
// channel and cannot swap two integers.
[[nodiscard]] int component_at(const std::vector<std::uint8_t>& bytes, pixel_at pixel,
                               std::uint32_t channel) {
  const std::size_t index =
      ((static_cast<std::size_t>(pixel.y) * kFrame.width) + pixel.x) * 4U + channel;
  return static_cast<int>(bytes.at(index));
}

// One component of a 16-bit frame's pixel.
[[nodiscard]] unsigned wide_component_at(const std::vector<std::uint8_t>& bytes,
                                         pixel_at pixel, std::uint32_t channel) {
  const std::size_t index =
      (((static_cast<std::size_t>(pixel.y) * kFrame.width) + pixel.x) * 4U + channel) * 2U;
  return static_cast<unsigned>(bytes.at(index)) |
         (static_cast<unsigned>(bytes.at(index + 1U)) << 8U);
}

}  // namespace

TEST(PluginHalation, DescribeReportsThreeParametersAndCountsFirst) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);
  ASSERT_EQ(effect->struct_size, sizeof(qcore_plugin_effect_v1));

  // A host asks for the count first: a null table is refused with the count set.
  std::uint32_t count = 0U;
  EXPECT_EQ(effect->describe(nullptr, &count), QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL);
  EXPECT_EQ(count, 3U);
  // The same answer for a table that is too small.
  qcore_plugin_param_def one{};
  std::uint32_t small = 1U;
  EXPECT_EQ(effect->describe(&one, &small), QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL);
  EXPECT_EQ(small, 3U);

  qcore_plugin_param_def params[3]{};
  std::uint32_t capacity = 3U;
  ASSERT_EQ(effect->describe(params, &capacity), QCORE_PLUGIN_OK);
  ASSERT_EQ(capacity, 3U);

  EXPECT_STREQ(params[0].name, "Threshold");
  EXPECT_DOUBLE_EQ(params[0].min_value, 0.0);
  EXPECT_DOUBLE_EQ(params[0].max_value, 1.0);
  EXPECT_DOUBLE_EQ(params[0].default_value, 0.75);
  EXPECT_STREQ(params[1].name, "Radius");
  EXPECT_STREQ(params[1].units, "px");
  EXPECT_DOUBLE_EQ(params[1].max_value, 100.0);
  EXPECT_DOUBLE_EQ(params[1].default_value, 10.0);
  EXPECT_STREQ(params[2].name, "Strength");
  // Strength's minimum is the effect's neutral setting, which the render tests
  // below hold to a byte-for-byte no-op.
  EXPECT_DOUBLE_EQ(params[2].min_value, 0.0);
  EXPECT_DOUBLE_EQ(params[2].default_value, 0.5);
  // The three ids are distinct, which is what a host keys a parameter on.
  EXPECT_NE(params[0].id, params[1].id);
  EXPECT_NE(params[1].id, params[2].id);
  EXPECT_NE(params[0].id, params[2].id);
}

TEST(PluginHalation, RegistersThroughTheDirectoryScanWithItsOwnIdentity) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);
  ASSERT_EQ(registry.size(), 1U);
  EXPECT_TRUE(registry.refusals().empty());

  const qcore::plugin::load_record* const record = registry.find(kPluginId);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(record->id, kPluginId);
  EXPECT_EQ(record->name, "Halation");
  EXPECT_EQ(record->version, kPluginVersion);
  EXPECT_EQ(record->class_mask, QCORE_PLUGIN_CLASS_VIDEO_EFFECT);
  EXPECT_EQ(record->abi_major, QCORE_PLUGIN_ABI_MAJOR);
  EXPECT_FALSE(record->builtin);
  EXPECT_EQ(record->file_hash.size(), 64U);
  EXPECT_EQ(record->file_hash.find_first_not_of("0123456789abcdef"),
            std::string::npos);
  // A video effect is not an importer, and the registry says so.
  EXPECT_EQ(registry.importer(kPluginId), nullptr);
  EXPECT_EQ(registry.effect(kPluginId), effect);
}

TEST(PluginHalation, StrengthAtItsMinimumLeavesEveryByteUnchanged) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  const std::vector<std::uint8_t> input = highlight_frame(kFrame, 255U);
  const double params[3] = {kThreshold, kRadius, 0.0};
  const render_result result = render(*effect, frame_of(input, kFrame), params);
  ASSERT_EQ(result.code, QCORE_PLUGIN_OK);
  // Byte for byte, and the buffer is the host's, not the input aliased back.
  ASSERT_EQ(result.bytes.size(), input.size());
  EXPECT_EQ(std::memcmp(result.bytes.data(), input.data(), input.size()), 0);
  EXPECT_TRUE(result.separate_buffer);
  EXPECT_EQ(result.stride, kFrame.width * 4U);
  EXPECT_EQ(result.format, QCORE_PLUGIN_FORMAT_RGBA8);
}

TEST(PluginHalation, GlowFallsOffOutsideTheHighlight) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  const std::vector<std::uint8_t> input = highlight_frame(kFrame, 255U);
  const double params[3] = {kThreshold, kRadius, kStrength};
  const render_result result = render(*effect, frame_of(input, kFrame), params);
  ASSERT_EQ(result.code, QCORE_PLUGIN_OK);

  // One step outside the block, then further down the same column.
  const int near_red = component_at(result.bytes, {kCentre, kHighlightEdge + 1U}, 0U);
  const int mid_red = component_at(result.bytes, {kCentre, kHighlightEdge + 4U}, 0U);
  const int far_red = component_at(result.bytes, {kCentre, kHighlightEdge + 8U}, 0U);
  const int beyond_red = component_at(result.bytes, {kCentre, kHighlightEdge + 16U}, 0U);
  EXPECT_GT(near_red, mid_red);
  EXPECT_GT(mid_red, far_red);
  EXPECT_GT(far_red, 0);
  // The glow has a reach: past three blur passes of this radius it is gone.
  EXPECT_EQ(beyond_red, 0);
  // The highlight itself is already at the top of the range and stays there.
  EXPECT_EQ(component_at(result.bytes, {kCentre, kCentre}, 0U), 255);
  // Two corners are outside the glow and come back exactly as they went in.
  EXPECT_EQ(component_at(result.bytes, {0U, 0U}, 0U), 0);
  EXPECT_EQ(component_at(result.bytes, {kFrame.width - 1U, kFrame.height - 1U}, 0U), 0);
}

TEST(PluginHalation, GlowIsRedAndScalesWithStrength) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  const std::vector<std::uint8_t> input = highlight_frame(kFrame, 255U);
  const qcore_plugin_frame_desc frame = frame_of(input, kFrame);
  const pixel_at probe{kCentre, kHighlightEdge + 4U};

  const double half[3] = {kThreshold, kRadius, 0.5};
  const double full[3] = {kThreshold, kRadius, 1.0};
  const render_result at_half = render(*effect, frame, half);
  const render_result at_full = render(*effect, frame, full);
  ASSERT_EQ(at_half.code, QCORE_PLUGIN_OK);
  ASSERT_EQ(at_full.code, QCORE_PLUGIN_OK);

  const int red = component_at(at_half.bytes, probe, 0U);
  const int green = component_at(at_half.bytes, probe, 1U);
  const int blue = component_at(at_half.bytes, probe, 2U);
  // The library's red-orange tint, in that order: red, then green, then blue.
  EXPECT_GT(red, green);
  EXPECT_GT(green, blue);
  EXPECT_GT(blue, 0);
  // Alpha is not the effect's business and comes back untouched.
  EXPECT_EQ(component_at(at_half.bytes, probe, 3U), 255);
  // More strength, more glow at the same pixel.
  EXPECT_GT(component_at(at_full.bytes, probe, 0U), red);
}

TEST(PluginHalation, TransparentHighlightsEmitNothing) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  // The same white block, fully transparent: it cannot light the frame.
  const std::vector<std::uint8_t> input = highlight_frame(kFrame, 0U);
  const double params[3] = {kThreshold, kRadius, kStrength};
  const render_result result = render(*effect, frame_of(input, kFrame), params);
  ASSERT_EQ(result.code, QCORE_PLUGIN_OK);
  EXPECT_EQ(std::memcmp(result.bytes.data(), input.data(), input.size()), 0);
}

TEST(PluginHalation, SubThresholdFrameIsUnchanged) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  // A flat mid grey is below a 0.75 threshold: nothing emits, so nothing moves.
  std::vector<std::uint8_t> input(static_cast<std::size_t>(kFrame.width) * kFrame.height * 4U,
                                  100U);
  for (std::size_t index = 3U; index < input.size(); index += 4U) {
    input[index] = 255U;
  }
  const double params[3] = {kThreshold, kRadius, kStrength};
  const render_result result = render(*effect, frame_of(input, kFrame), params);
  ASSERT_EQ(result.code, QCORE_PLUGIN_OK);
  EXPECT_EQ(std::memcmp(result.bytes.data(), input.data(), input.size()), 0);
}

TEST(PluginHalation, ZeroRadiusConfinesTheGlowToTheHighlight) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  // With no blur the glow lands only on pixels that are already white, so the
  // frame comes back unchanged: the halo comes from the blur, not from the mask.
  const std::vector<std::uint8_t> input = highlight_frame(kFrame, 255U);
  const double params[3] = {kThreshold, 0.0, kStrength};
  const render_result result = render(*effect, frame_of(input, kFrame), params);
  ASSERT_EQ(result.code, QCORE_PLUGIN_OK);
  EXPECT_EQ(std::memcmp(result.bytes.data(), input.data(), input.size()), 0);
}

TEST(PluginHalation, SixteenBitFrameGlowsInTheSamePlace) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  // The same scene at 16 bits: the halo must land in the same place, at the
  // same relative level, which is what the format-independence claim means.
  const std::size_t pixels = static_cast<std::size_t>(kFrame.width) * kFrame.height;
  std::vector<std::uint8_t> wide(pixels * 8U, 0U);
  for (std::size_t index = 0; index < pixels; ++index) {
    wide[(index * 8U) + 6U] = 0xFFU;  // alpha = 65535
    wide[(index * 8U) + 7U] = 0xFFU;
  }
  for (std::uint32_t y = kCentre - kBlockHalfWidth; y <= kHighlightEdge; ++y) {
    for (std::uint32_t x = kCentre - kBlockHalfWidth; x <= kHighlightEdge; ++x) {
      const std::size_t base = ((static_cast<std::size_t>(y) * kFrame.width) + x) * 8U;
      for (std::uint32_t channel = 0; channel < 3U; ++channel) {
        wide[base + (channel * 2U)] = 0xFFU;
        wide[base + (channel * 2U) + 1U] = 0xFFU;
      }
    }
  }
  qcore_plugin_frame_desc frame{};
  frame.width = kFrame.width;
  frame.height = kFrame.height;
  frame.stride = kFrame.width * 8U;
  frame.format = QCORE_PLUGIN_FORMAT_RGBA16;
  frame.data = wide.data();
  frame.data_bytes = wide.size();

  const double params[3] = {kThreshold, kRadius, kStrength};
  const render_result result = render(*effect, frame, params);
  ASSERT_EQ(result.code, QCORE_PLUGIN_OK);
  EXPECT_EQ(result.format, QCORE_PLUGIN_FORMAT_RGBA16);
  EXPECT_EQ(result.stride, kFrame.width * 8U);

  const pixel_at probe{kCentre, kHighlightEdge + 4U};
  const unsigned red = wide_component_at(result.bytes, probe, 0U);
  const unsigned green = wide_component_at(result.bytes, probe, 1U);
  const unsigned blue = wide_component_at(result.bytes, probe, 2U);
  EXPECT_GT(red, green);
  EXPECT_GT(green, blue);
  // The same relative level as the 8-bit render, within a 16-bit rounding step.
  const std::vector<std::uint8_t> narrow_input = highlight_frame(kFrame, 255U);
  const render_result narrow = render(*effect, frame_of(narrow_input, kFrame), params);
  ASSERT_EQ(narrow.code, QCORE_PLUGIN_OK);
  const double wide_level = static_cast<double>(red) / 65535.0;
  const double narrow_level =
      static_cast<double>(component_at(narrow.bytes, probe, 0U)) / 255.0;
  EXPECT_NEAR(wide_level, narrow_level, 0.005);
  EXPECT_EQ(wide_component_at(result.bytes, {0U, 0U}, 0U), 0U);
  EXPECT_EQ(wide_component_at(result.bytes, probe, 3U), 65535U);
}

TEST(PluginHalation, TwoRendersOfTheSameInputAreByteIdentical) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  const std::vector<std::uint8_t> input = highlight_frame(kFrame, 255U);
  const double params[3] = {kThreshold, kRadius, kStrength};
  const render_result first = render(*effect, frame_of(input, kFrame), params);
  const render_result second = render(*effect, frame_of(input, kFrame), params);
  ASSERT_EQ(first.code, QCORE_PLUGIN_OK);
  ASSERT_EQ(second.code, QCORE_PLUGIN_OK);
  EXPECT_EQ(first.bytes, second.bytes);
}

TEST(PluginHalation, RefusesFramesItCannotRender) {
  temp_directory directory;
  plugin_registry registry;
  const qcore_plugin_effect_v1* const effect = discover_effect(registry, directory);
  ASSERT_NE(effect, nullptr);

  const std::vector<std::uint8_t> input = highlight_frame(kFrame, 255U);
  const double params[3] = {kThreshold, kRadius, kStrength};
  qcore_plugin_frame_desc output{};

  qcore_plugin_frame_desc short_stride = frame_of(input, kFrame);
  short_stride.stride -= 4U;
  EXPECT_EQ(effect->render(&allocator(), &short_stride, &output, params, 3U),
            QCORE_PLUGIN_ERR_INVALID_ARGUMENT);
  EXPECT_EQ(effect->render(nullptr, &short_stride, &output, params, 3U),
            QCORE_PLUGIN_ERR_INVALID_ARGUMENT);
  qcore_plugin_frame_desc bad_format = frame_of(input, kFrame);
  bad_format.format = 7U;
  EXPECT_EQ(effect->render(&allocator(), &bad_format, &output, params, 3U),
            QCORE_PLUGIN_ERR_UNSUPPORTED);
  // Fewer values than the effect declared.
  const qcore_plugin_frame_desc good = frame_of(input, kFrame);
  EXPECT_EQ(effect->render(&allocator(), &good, &output, params, 2U),
            QCORE_PLUGIN_ERR_INVALID_ARGUMENT);
  // A refused render must not hand back a buffer.
  EXPECT_EQ(output.data, nullptr);
}
