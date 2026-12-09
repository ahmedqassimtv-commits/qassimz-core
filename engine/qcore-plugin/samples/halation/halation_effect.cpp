// Halation — a real effect from the generated effect library, ported onto the
// public plugin ABI (ORDER 65 item 5 / Stage F). It includes
// "qcore/plugin/api.h" and nothing else from qcore, so it is a third-party
// plugin in the sense the header means: the C standard library is its only
// dependency.
//
// The effect is the library's halation: a highlight mask, blurred into a wide
// red-orange halo and added back over the frame. Two things differ from the
// library source, both defects that only show up inside this host, and both
// fixed at the cause rather than worked around:
//
//   1. The library thresholds and adds in the frame's stored values. A v1
//      plugin frame is BT.709 encoded (the convention the built-in exposure
//      adapter in src/builtins.cpp and the exposure sample both work to), so
//      adding glow to encoded values adds light in the wrong space: a halo
//      measured in display code values is not a halo measured in light. The
//      port decodes to linear, builds the mask from linear luminance, blurs
//      and adds in linear, and re-encodes once at the end.
//   2. The library never reads the source alpha, so a fully transparent bright
//      pixel emits a full-strength halo. The port weights the mask by the
//      emitting pixel's alpha: a transparent pixel emits nothing.
//
// The threshold parameter keeps the library's display-referred meaning (the
// number is an encoded luminance, which is what a colourist reads off the
// scopes), and is converted to linear before it is compared with linear
// luminance.
#define QCORE_PLUGIN_BUILD 1
#include "qcore/plugin/api.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace {

constexpr uint32_t kParamThreshold = 1U;
constexpr uint32_t kParamRadius = 2U;
constexpr uint32_t kParamStrength = 3U;
constexpr uint32_t kParamCount = 3U;
constexpr uint32_t kSliderControl = 1U;

// The glow's colour in linear light, the library's tint unchanged.
constexpr float kTintRed = 1.0F;
constexpr float kTintGreen = 0.25F;
constexpr float kTintBlue = 0.05F;

// The library blurs the highlight mask with three box passes, which is the
// usual cheap Gaussian approximation; the parameter is the radius of one pass.
constexpr int kBlurPasses = 3;

// BT.709 luminance weights, applied to linear values.
constexpr float kLumaRed = 0.2126F;
constexpr float kLumaGreen = 0.7152F;
constexpr float kLumaBlue = 0.0722F;

// ITU-R BT.709 transfer pair. The same pair the exposure sample implements
// independently, and the same one qcore-color's encoded_to_linear /
// linear_to_encoded implement for the built-in adapter.
float to_linear(float encoded) {
  if (!(encoded > 0.0F)) {
    return 0.0F;
  }
  if (encoded < 0.081F) {
    return encoded / 4.5F;
  }
  return powf((encoded + 0.099F) / 1.099F, 1.0F / 0.45F);
}

float to_encoded(float linear) {
  if (!(linear > 0.0F)) {
    return 0.0F;
  }
  if (linear < 0.018F) {
    return 4.5F * linear;
  }
  return 1.099F * powf(linear, 0.45F) - 0.099F;
}

float clamp01(float value) {
  if (!(value > 0.0F)) {
    return 0.0F;
  }
  if (value > 1.0F) {
    return 1.0F;
  }
  return value;
}

// One pixel's component access into a frame that is either 8-bit or 16-bit.
struct frame_bytes {
  const uint8_t* data;
  bool wide;

  float load(size_t index) const {
    if (!wide) {
      return static_cast<float>(data[index]) / 255.0F;
    }
    const uint16_t value = static_cast<uint16_t>(
        static_cast<uint16_t>(data[index * 2U]) |
        (static_cast<uint16_t>(data[index * 2U + 1U]) << 8U));
    return static_cast<float>(value) / 65535.0F;
  }
};

struct component_write {
  size_t index;
  float value;
};

struct row_sink {
  uint8_t* row;
  bool wide;
};

void store(const row_sink& sink, const component_write& write) {
  const float clamped = clamp01(write.value);
  if (!sink.wide) {
    sink.row[write.index] = static_cast<uint8_t>(lroundf(clamped * 255.0F));
    return;
  }
  const uint16_t wide_value = static_cast<uint16_t>(lroundf(clamped * 65535.0F));
  sink.row[write.index * 2U] = static_cast<uint8_t>(wide_value & 0xFFU);
  sink.row[write.index * 2U + 1U] = static_cast<uint8_t>(wide_value >> 8U);
}

int32_t describe_params(qcore_plugin_param_def* out, uint32_t* count) {
  if (count == nullptr) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  if (out == nullptr || *count < kParamCount) {
    *count = kParamCount;
    return QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL;
  }
  out[0].id = kParamThreshold;
  out[0].control = kSliderControl;
  out[0].min_value = 0.0;
  out[0].max_value = 1.0;
  out[0].default_value = 0.75;
  out[0].name = "Threshold";
  out[0].units = "";
  out[1].id = kParamRadius;
  out[1].control = kSliderControl;
  out[1].min_value = 0.0;
  out[1].max_value = 100.0;
  out[1].default_value = 10.0;
  out[1].name = "Radius";
  out[1].units = "px";
  out[2].id = kParamStrength;
  out[2].control = kSliderControl;
  out[2].min_value = 0.0;
  out[2].max_value = 2.0;
  out[2].default_value = 0.5;
  out[2].name = "Strength";
  out[2].units = "";
  *count = kParamCount;
  return QCORE_PLUGIN_OK;
}

// One separable box pass over a single float plane, clamped at the edges, the
// shape of the library's ImageRGBAF::fastBoxBlur reduced to one channel. The
// running sums are double: three passes of a 201-tap window over a plane whose
// values are in [0, 1] lose more to float drift than the plane can afford.
struct plane_size {
  uint32_t width;
  uint32_t height;
};

void box_pass(const float* source, float* target, plane_size size, int radius,
              bool horizontal) {
  const uint32_t width = size.width;
  const uint32_t height = size.height;
  if (radius <= 0) {
    memcpy(target, source, static_cast<size_t>(width) * height * sizeof(float));
    return;
  }
  const uint32_t lines = horizontal ? height : width;
  const uint32_t span = horizontal ? width : height;
  const double inverse = 1.0 / static_cast<double>(2 * radius + 1);
  for (uint32_t line = 0; line < lines; ++line) {
    auto at = [&](int64_t index) -> float {
      const int64_t last = static_cast<int64_t>(span) - 1;
      const int64_t clamped = index < 0 ? 0 : (index > last ? last : index);
      const uint32_t position = static_cast<uint32_t>(clamped);
      const size_t offset =
          horizontal ? static_cast<size_t>(line) * width + position
                     : static_cast<size_t>(position) * width + line;
      return source[offset];
    };
    auto put = [&](uint32_t position, float value) {
      const size_t offset =
          horizontal ? static_cast<size_t>(line) * width + position
                     : static_cast<size_t>(position) * width + line;
      target[offset] = value;
    };
    double sum = 0.0;
    for (int tap = -radius; tap <= radius; ++tap) {
      sum += static_cast<double>(at(tap));
    }
    for (uint32_t position = 0; position < span; ++position) {
      put(position, static_cast<float>(sum * inverse));
      const int64_t leaving = static_cast<int64_t>(position) - radius;
      const int64_t entering = static_cast<int64_t>(position) + radius + 1;
      sum += static_cast<double>(at(entering)) - static_cast<double>(at(leaving));
    }
  }
}

int32_t render_halation(const qcore_plugin_allocator_v1* allocator,
                        const qcore_plugin_frame_desc* in,
                        qcore_plugin_frame_desc* out, const double* params,
                        uint32_t param_count) {
  if (allocator == nullptr || in == nullptr || out == nullptr || params == nullptr ||
      param_count < kParamCount) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  if (allocator->alloc == nullptr || allocator->free == nullptr ||
      in->data == nullptr || in->width == 0U || in->height == 0U) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  const bool wide = in->format == QCORE_PLUGIN_FORMAT_RGBA16;
  if (!wide && in->format != QCORE_PLUGIN_FORMAT_RGBA8) {
    return QCORE_PLUGIN_ERR_UNSUPPORTED;
  }
  const size_t component_bytes = wide ? 2U : 1U;
  const size_t row_bytes = static_cast<size_t>(in->width) * 4U * component_bytes;
  if (in->stride < row_bytes) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  const size_t pixels = static_cast<size_t>(in->width) * in->height;
  if (pixels / in->width != in->height || pixels > SIZE_MAX / sizeof(float)) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  const size_t total = row_bytes * in->height;
  if (total / row_bytes != in->height) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }

  const float threshold = clamp01(static_cast<float>(params[0]));
  const float radius_param = static_cast<float>(params[1]);
  const float strength = static_cast<float>(params[2]);
  const float threshold_linear = to_linear(threshold);
  const double radius_clamped =
      radius_param < 0.0F ? 0.0 : (radius_param > 100.0F ? 100.0 : static_cast<double>(radius_param));
  const uint32_t radius = static_cast<uint32_t>(lround(radius_clamped));
  const float gain = strength > 0.0F ? strength : 0.0F;

  void* const block = allocator->alloc(allocator->user, total);
  if (block == nullptr) {
    return QCORE_PLUGIN_ERR_INTERNAL;
  }
  uint8_t* const bytes = static_cast<uint8_t*>(block);
  memset(bytes, 0, total);

  // A render that adds nothing copies the frame instead of re-encoding it, so
  // an effect at its neutral setting cannot perturb a pixel by a rounding step.
  bool glow_added = false;

  float* mask = nullptr;
  float* scratch = nullptr;
  if (gain > 0.0F) {
    void* const mask_block = allocator->alloc(allocator->user, pixels * sizeof(float));
    void* const scratch_block = allocator->alloc(allocator->user, pixels * sizeof(float));
    if (mask_block == nullptr || scratch_block == nullptr) {
      if (mask_block != nullptr) {
        allocator->free(allocator->user, mask_block);
      }
      if (scratch_block != nullptr) {
        allocator->free(allocator->user, scratch_block);
      }
      allocator->free(allocator->user, block);
      return QCORE_PLUGIN_ERR_INTERNAL;
    }
    mask = static_cast<float*>(mask_block);
    scratch = static_cast<float*>(scratch_block);
    memset(mask, 0, pixels * sizeof(float));
    memset(scratch, 0, pixels * sizeof(float));

    const float denominator = 1.0F - threshold_linear > 1.0e-4F ? 1.0F - threshold_linear : 1.0e-4F;
    for (uint32_t y = 0; y < in->height; ++y) {
      const frame_bytes source{in->data + (static_cast<size_t>(y) * in->stride), wide};
      for (uint32_t x = 0; x < in->width; ++x) {
        const size_t index = static_cast<size_t>(x) * 4U;
        const float alpha = clamp01(source.load(index + 3U));
        if (!(alpha > 0.0F)) {
          continue;
        }
        const float red = to_linear(clamp01(source.load(index)));
        const float green = to_linear(clamp01(source.load(index + 1U)));
        const float blue = to_linear(clamp01(source.load(index + 2U)));
        const float luminance =
            (kLumaRed * red) + (kLumaGreen * green) + (kLumaBlue * blue);
        if (!(luminance > threshold_linear)) {
          continue;
        }
        const float knee = (luminance - threshold_linear) / denominator;
        mask[(static_cast<size_t>(y) * in->width) + x] = clamp01(knee * alpha);
      }
    }

    const plane_size size{in->width, in->height};
    for (int pass = 0; pass < kBlurPasses; ++pass) {
      box_pass(mask, scratch, size, static_cast<int>(radius), true);
      box_pass(scratch, mask, size, static_cast<int>(radius), false);
    }

    for (size_t index = 0; index < pixels; ++index) {
      if (mask[index] > 0.0F) {
        glow_added = true;
        break;
      }
    }
  }

  for (uint32_t y = 0; y < in->height; ++y) {
    const frame_bytes source{in->data + (static_cast<size_t>(y) * in->stride), wide};
    uint8_t* const target = bytes + (static_cast<size_t>(y) * row_bytes);
    if (!glow_added) {
      memcpy(target, in->data + (static_cast<size_t>(y) * in->stride), row_bytes);
      continue;
    }
    const float* const row_mask = mask + (static_cast<size_t>(y) * in->width);
    for (uint32_t x = 0; x < in->width; ++x) {
      const size_t index = static_cast<size_t>(x) * 4U;
      const float glow = row_mask[x] * gain;
      const float red = to_linear(clamp01(source.load(index))) + (glow * kTintRed);
      const float green = to_linear(clamp01(source.load(index + 1U))) + (glow * kTintGreen);
      const float blue = to_linear(clamp01(source.load(index + 2U))) + (glow * kTintBlue);
      const row_sink sink{target, wide};
      store(sink, {index, to_encoded(red)});
      store(sink, {index + 1U, to_encoded(green)});
      store(sink, {index + 2U, to_encoded(blue)});
      store(sink, {index + 3U, source.load(index + 3U)});
    }
  }

  if (mask != nullptr) {
    allocator->free(allocator->user, mask);
  }
  if (scratch != nullptr) {
    allocator->free(allocator->user, scratch);
  }

  out->width = in->width;
  out->height = in->height;
  out->stride = static_cast<uint32_t>(row_bytes);
  out->format = in->format;
  out->data = bytes;
  out->data_bytes = total;
  return QCORE_PLUGIN_OK;
}

const qcore_plugin_metadata_v1 kMetadata = {
    sizeof(qcore_plugin_metadata_v1),
    QCORE_PLUGIN_ABI_MAJOR,
    QCORE_PLUGIN_ABI_MINOR,
    "qassimz.halation",
    "Halation",
    "1.0.0",
    QCORE_PLUGIN_CLASS_VIDEO_EFFECT,
    QCORE_PLUGIN_FLAG_NONE};

const qcore_plugin_effect_v1 kEffect = {sizeof(qcore_plugin_effect_v1),
                                        &describe_params, &render_halation};

}  // namespace

extern "C" {

QCORE_PLUGIN_EXPORT const qcore_plugin_metadata_v1* qcore_plugin_metadata(void) {
  return &kMetadata;
}

QCORE_PLUGIN_EXPORT const qcore_plugin_effect_v1* qcore_plugin_effect_video(void) {
  return &kEffect;
}

}  // extern "C"
