// A sample video effect built from the public ABI header alone (ORDER 65 Stage
// F). It includes "qcore/plugin/api.h" and nothing else from qcore, which is the
// proof that the header is sufficient for a third-party plugin.
//
// The effect is exposure in stops: a per-channel gain of 2^stops applied in
// linear light. It is written independently of the built-in adapter in
// src/builtins.cpp, and the test compares the two outputs within a stated
// tolerance, so the comparison is a real cross-check rather than a call into the
// same code twice.
#define QCORE_PLUGIN_BUILD 1
#include "qcore/plugin/api.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace {

constexpr uint32_t kParamIdStops = 1U;
constexpr uint32_t kSliderControl = 1U;

// ITU-R BT.709 transfer pair, the space the host states for v1 frames.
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

struct component_row {
  const uint8_t* bytes;
  bool wide;

  float load(size_t index) const {
    if (!wide) {
      return static_cast<float>(bytes[index]) / 255.0F;
    }
    const uint16_t value = static_cast<uint16_t>(
        static_cast<uint16_t>(bytes[index * 2U]) |
        (static_cast<uint16_t>(bytes[index * 2U + 1U]) << 8U));
    return static_cast<float>(value) / 65535.0F;
  }
};

struct component_at {
  size_t index;
  float value;
};

struct target_row {
  uint8_t* bytes;
  bool wide;

  void store(const component_at& at) const {
    const size_t index = at.index;
    float clamped = at.value;
    if (!(clamped >= 0.0F)) {
      clamped = 0.0F;
    }
    if (clamped > 1.0F) {
      clamped = 1.0F;
    }
    if (!wide) {
      bytes[index] = static_cast<uint8_t>(lroundf(clamped * 255.0F));
      return;
    }
    const uint16_t value = static_cast<uint16_t>(lroundf(clamped * 65535.0F));
    bytes[index * 2U] = static_cast<uint8_t>(value & 0xFFU);
    bytes[index * 2U + 1U] = static_cast<uint8_t>(value >> 8U);
  }
};

int32_t describe_params(qcore_plugin_param_def* out, uint32_t* count) {
  if (count == nullptr) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  if (out == nullptr || *count < 1U) {
    *count = 1U;
    return QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL;
  }
  out[0].id = kParamIdStops;
  out[0].control = kSliderControl;
  out[0].min_value = -5.0;
  out[0].max_value = 5.0;
  out[0].default_value = 0.0;
  out[0].name = "Stops";
  out[0].units = "stops";
  *count = 1U;
  return QCORE_PLUGIN_OK;
}

int32_t render_exposure(const qcore_plugin_allocator_v1* allocator,
                        const qcore_plugin_frame_desc* in,
                        qcore_plugin_frame_desc* out, const double* params,
                        uint32_t param_count) {
  if (allocator == nullptr || in == nullptr || out == nullptr || params == nullptr ||
      param_count < 1U) {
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
  const size_t stride = static_cast<size_t>(in->width) * 4U * component_bytes;
  if (in->stride < stride) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  const size_t total = stride * static_cast<size_t>(in->height);
  void* const block = allocator->alloc(allocator->user, total);
  if (block == nullptr) {
    return QCORE_PLUGIN_ERR_INTERNAL;
  }
  uint8_t* const bytes = static_cast<uint8_t*>(block);
  memset(bytes, 0, total);
  const float gain = powf(2.0F, static_cast<float>(params[0]));
  for (uint32_t y = 0; y < in->height; ++y) {
    const component_row source{in->data + (static_cast<size_t>(y) * in->stride), wide};
    const target_row target{bytes + (static_cast<size_t>(y) * stride), wide};
    for (uint32_t x = 0; x < in->width; ++x) {
      const size_t index = static_cast<size_t>(x) * 4U;
      for (uint32_t channel = 0; channel < 3U; ++channel) {
        const float linear = to_linear(source.load(index + channel));
        target.store(component_at{index + channel, to_encoded(linear * gain)});
      }
      target.store(component_at{index + 3U, source.load(index + 3U)});
    }
  }
  out->width = in->width;
  out->height = in->height;
  out->stride = static_cast<uint32_t>(stride);
  out->format = in->format;
  out->data = bytes;
  out->data_bytes = total;
  return QCORE_PLUGIN_OK;
}

const qcore_plugin_metadata_v1 kMetadata = {
    sizeof(qcore_plugin_metadata_v1),
    QCORE_PLUGIN_ABI_MAJOR,
    QCORE_PLUGIN_ABI_MINOR,
    "sample.exposure",
    "Sample exposure",
    "1.0.0",
    QCORE_PLUGIN_CLASS_VIDEO_EFFECT,
    QCORE_PLUGIN_FLAG_NONE};

const qcore_plugin_effect_v1 kEffect = {sizeof(qcore_plugin_effect_v1),
                                        &describe_params, &render_exposure};

}  // namespace

extern "C" {

QCORE_PLUGIN_EXPORT const qcore_plugin_metadata_v1* qcore_plugin_metadata(void) {
  return &kMetadata;
}

QCORE_PLUGIN_EXPORT const qcore_plugin_effect_v1* qcore_plugin_effect_video(void) {
  return &kEffect;
}

}  // extern "C"
