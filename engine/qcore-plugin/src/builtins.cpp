// The two built-in adapters (ORDER 65 Stage F): qcore-image's still decoder as a
// v1 importer, and one qcore-color control as a v1 video effect.
//
// Both are ordinary v1 class tables whose function pointers point into this
// module, so the host code that drives a built-in is the same code that drives
// a third-party plugin.
//
// LIMITATION, stated because the ABI causes it: v1 hands an importer a 64 KiB
// prefix of the stream and nothing else, and v1 has no callbacks into the host.
// The still importer therefore decodes the bytes it was given and refuses a file
// that needs more than that prefix. A real importer of a large file needs either
// a host byte source or a path in `open`, which is a v2 ABI question, not
// something this module can invent.
#include "qcore/plugin/builtins.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <span>
#include <utility>
#include <vector>

#include "detail/error_util.hpp"
#include "qcore/color/colour_space.hpp"
#include "qcore/color/evaluator.hpp"
#include "qcore/color/preset.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/identify.hpp"
#include "qcore/media/frame.hpp"

namespace qcore::plugin {
namespace {

[[nodiscard]] bool allocator_ready(
    const qcore_plugin_allocator_v1* allocator) noexcept {
  return allocator != nullptr &&
         allocator->struct_size >= sizeof(qcore_plugin_allocator_v1) &&
         allocator->alloc != nullptr && allocator->free != nullptr;
}

// The ABI frame as the one frame descriptor qcore-media validates, so the
// boundary refuses a frame the rest of the engine would refuse too.
[[nodiscard]] qcore::result<qcore::media::frame_desc> to_media_frame(
    const qcore_plugin_frame_desc& frame) {
  if (frame.format != QCORE_PLUGIN_FORMAT_RGBA8 &&
      frame.format != QCORE_PLUGIN_FORMAT_RGBA16) {
    return qcore::result<qcore::media::frame_desc>::err(detail::plugin_error(
        errors::kFrameRefused,
        "format " + std::to_string(frame.format) + " is not a v1 pixel format"));
  }
  qcore::media::frame_desc media_frame;
  media_frame.width = frame.width;
  media_frame.height = frame.height;
  media_frame.stride = frame.stride;
  media_frame.format = static_cast<qcore::media::pixel_format>(frame.format);
  media_frame.data = frame.data;
  media_frame.data_bytes = frame.data_bytes;
  const auto checked = qcore::media::validate(media_frame);
  if (!checked.has_value()) {
    return qcore::result<qcore::media::frame_desc>::err(
        detail::plugin_error(errors::kFrameRefused, checked.error().message));
  }
  return qcore::result<qcore::media::frame_desc>::ok(media_frame);
}

// --- built-in importer: qcore-image -----------------------------------------

struct still_stream {
  still_stream(qcore::image::decoded_image decoded,
               const qcore_plugin_allocator_v1& host_allocator)
      : image(std::move(decoded)), allocator(host_allocator) {}

  qcore::image::decoded_image image;
  qcore_plugin_allocator_v1 allocator;
  bool frame_read = false;
};

std::int32_t still_probe(const std::uint8_t* head, std::size_t head_len) {
  if (head == nullptr || head_len == 0) {
    return QCORE_PLUGIN_CONFIDENCE_NO;
  }
  const qcore::image::format_id format =
      qcore::image::identify_format(std::span<const std::uint8_t>(head, head_len));
  return format == qcore::image::format_id::unknown ? QCORE_PLUGIN_CONFIDENCE_NO
                                                    : QCORE_PLUGIN_CONFIDENCE_CERTAIN;
}

std::int32_t still_open(const qcore_plugin_allocator_v1* allocator,
                        const std::uint8_t* head, std::size_t head_len,
                        void** handle) {
  if (handle == nullptr || !allocator_ready(allocator) || head == nullptr ||
      head_len == 0) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  *handle = nullptr;
  auto decoded = qcore::image::decode_bytes(
      std::span<const std::byte>(reinterpret_cast<const std::byte*>(head), head_len));
  if (!decoded.has_value()) {
    return QCORE_PLUGIN_ERR_UNSUPPORTED;
  }
  auto* stream =
      new (std::nothrow) still_stream(std::move(decoded).take_value(), *allocator);
  if (stream == nullptr) {
    return QCORE_PLUGIN_ERR_INTERNAL;
  }
  *handle = stream;
  return QCORE_PLUGIN_OK;
}

std::int32_t still_read_frame(void* handle, qcore_plugin_frame_desc* out) {
  if (handle == nullptr || out == nullptr) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  auto* stream = static_cast<still_stream*>(handle);
  if (stream->frame_read) {
    // v1 decodes the first frame of a still and stops; a second call is not an
    // error the caller can act on, so it is a refusal with a name.
    return QCORE_PLUGIN_ERR_UNSUPPORTED;
  }
  const qcore::image::pixel_buffer& pixels = stream->image.image().access().pixels;
  const std::size_t row_bytes = pixels.stride_bytes();
  const std::size_t total = row_bytes * static_cast<std::size_t>(pixels.height());
  void* const block = stream->allocator.alloc(stream->allocator.user, total);
  if (block == nullptr) {
    return QCORE_PLUGIN_ERR_INTERNAL;
  }
  const std::span<const std::byte> source = pixels.bytes();
  std::memcpy(block, source.data(), total);
  out->width = pixels.width();
  out->height = pixels.height();
  out->stride = static_cast<std::uint32_t>(row_bytes);
  out->format = QCORE_PLUGIN_FORMAT_RGBA16;
  out->data = static_cast<std::uint8_t*>(block);
  out->data_bytes = total;
  stream->frame_read = true;
  return QCORE_PLUGIN_OK;
}

void still_close(void* handle) {
  delete static_cast<still_stream*>(handle);
}

// --- built-in effect: one qcore-color control -------------------------------

constexpr std::uint32_t kExposureParamId = 1U;
constexpr std::uint32_t kSliderControl = 1U;
constexpr std::uint32_t kExposureParamCount = 1U;

std::int32_t exposure_describe(qcore_plugin_param_def* out, std::uint32_t* count) {
  if (count == nullptr) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  if (out == nullptr || *count < kExposureParamCount) {
    *count = kExposureParamCount;
    return QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL;
  }
  out[0].id = kExposureParamId;
  out[0].control = kSliderControl;
  out[0].min_value = -5.0;
  out[0].max_value = 5.0;
  out[0].default_value = 0.0;
  out[0].name = "Stops";
  out[0].units = "stops";
  *count = kExposureParamCount;
  return QCORE_PLUGIN_OK;
}

// One row of an ABI frame, as a value with a load and a store. A struct rather
// than a pair of free functions taking (row, index, value, wide): four adjacent
// parameters of convertible types is exactly the shape a caller can swap by
// mistake, and this module cannot afford that on a pixel path.
// A component value with the position it belongs at. One parameter, because
// (index, value) is a pair a caller can swap and the tidy gate refuses it.
struct component_at {
  std::size_t index = 0;
  float value = 0.0F;
};

struct component_row {
  std::uint8_t* bytes = nullptr;
  bool wide = false;

  [[nodiscard]] float load(std::size_t index) const {
    if (!wide) {
      return static_cast<float>(bytes[index]) / 255.0F;
    }
    const auto value = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[index * 2U]) |
        (static_cast<std::uint16_t>(bytes[index * 2U + 1U]) << 8U));
    return static_cast<float>(value) / 65535.0F;
  }

  void store(const component_at& at) const {
    const std::size_t index = at.index;
    const float clamped =
        std::isfinite(at.value) ? std::fmin(std::fmax(at.value, 0.0F), 1.0F) : 0.0F;
    if (!wide) {
      bytes[index] = static_cast<std::uint8_t>(std::lround(clamped * 255.0F));
      return;
    }
    const auto value = static_cast<std::uint16_t>(std::lround(clamped * 65535.0F));
    bytes[index * 2U] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[index * 2U + 1U] = static_cast<std::uint8_t>(value >> 8U);
  }
};

std::int32_t exposure_render(const qcore_plugin_allocator_v1* allocator,
                             const qcore_plugin_frame_desc* in,
                             qcore_plugin_frame_desc* out, const double* params,
                             std::uint32_t param_count) {
  if (!allocator_ready(allocator) || in == nullptr || out == nullptr ||
      params == nullptr || param_count < kExposureParamCount) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  const auto checked = to_media_frame(*in);
  if (!checked.has_value()) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  const bool wide = in->format == QCORE_PLUGIN_FORMAT_RGBA16;
  const std::uint32_t components_per_pixel = 4U;
  const std::size_t component_bytes = wide ? 2U : 1U;

  qcore::color::linear_image image;
  image.width = in->width;
  image.height = in->height;
  image.space = qcore::color::working_space::rec709;
  image.rgba.resize(static_cast<std::size_t>(in->width) * in->height *
                    components_per_pixel);
  for (std::uint32_t y = 0; y < in->height; ++y) {
    const component_row row{in->data + (static_cast<std::size_t>(y) * in->stride), wide};
    const std::size_t row_start = static_cast<std::size_t>(y) * in->width * components_per_pixel;
    for (std::uint32_t x = 0; x < in->width; ++x) {
      const std::size_t base = row_start + (static_cast<std::size_t>(x) * components_per_pixel);
      const std::size_t source = static_cast<std::size_t>(x) * components_per_pixel;
      for (std::uint32_t channel = 0; channel < 3U; ++channel) {
        image.rgba[base + channel] = qcore::color::encoded_to_linear(
            row.load(source + channel), qcore::color::working_space::rec709);
      }
      image.rgba[base + 3U] = row.load(source + 3U);
    }
  }
  (void)component_bytes;

  qcore::color::preset chain;
  chain.id = "qcore.builtin.exposure";
  chain.name = "Exposure";
  chain.space = qcore::color::working_space::rec709;
  qcore::color::effect_node node;
  node.id = "exposure";
  node.set_param("stops", static_cast<float>(params[0]));
  chain.effects.push_back(std::move(node));

  auto evaluated = qcore::color::evaluate_preset(image, chain);
  if (!evaluated.has_value()) {
    return QCORE_PLUGIN_ERR_INTERNAL;
  }
  const qcore::color::linear_image& result = evaluated.value();

  const std::size_t stride = static_cast<std::size_t>(in->width) *
                             components_per_pixel * component_bytes;
  const std::size_t total = stride * in->height;
  void* const block = allocator->alloc(allocator->user, total);
  if (block == nullptr) {
    return QCORE_PLUGIN_ERR_INTERNAL;
  }
  auto* const bytes = static_cast<std::uint8_t*>(block);
  for (std::uint32_t y = 0; y < in->height; ++y) {
    const component_row row{bytes + (static_cast<std::size_t>(y) * stride), wide};
    const std::size_t row_start = static_cast<std::size_t>(y) * in->width * components_per_pixel;
    for (std::uint32_t x = 0; x < in->width; ++x) {
      const std::size_t base = row_start + (static_cast<std::size_t>(x) * components_per_pixel);
      const std::size_t target = static_cast<std::size_t>(x) * components_per_pixel;
      for (std::uint32_t channel = 0; channel < 3U; ++channel) {
        row.store(component_at{target + channel,
                               qcore::color::linear_to_encoded(
                                   result.rgba[base + channel],
                                   qcore::color::working_space::rec709)});
      }
      row.store(component_at{target + 3U, result.rgba[base + 3U]});
    }
  }

  out->width = in->width;
  out->height = in->height;
  out->stride = static_cast<std::uint32_t>(stride);
  out->format = in->format;
  out->data = bytes;
  out->data_bytes = total;
  return QCORE_PLUGIN_OK;
}

const qcore_plugin_importer_v1 kStillImporter = {
    sizeof(qcore_plugin_importer_v1), &still_probe, &still_open, &still_read_frame,
    &still_close};

const qcore_plugin_effect_v1 kExposureEffect = {sizeof(qcore_plugin_effect_v1),
                                                &exposure_describe, &exposure_render};

}  // namespace

result<void> register_builtins(plugin_registry& registry) {
  load_record importer_record;
  importer_record.id = kBuiltinImporterId;
  importer_record.name = "qcore still-image importer";
  importer_record.version = "1";
  importer_record.class_mask = QCORE_PLUGIN_CLASS_IMPORTER;
  importer_record.abi_major = QCORE_PLUGIN_ABI_MAJOR;
  importer_record.abi_minor = QCORE_PLUGIN_ABI_MINOR;
  importer_record.builtin = true;
  auto added = registry.add_builtin(importer_record, &kStillImporter, nullptr);
  if (!added.has_value()) {
    return added;
  }

  load_record effect_record;
  effect_record.id = kBuiltinEffectId;
  effect_record.name = "qcore exposure";
  effect_record.version = "1";
  effect_record.class_mask = QCORE_PLUGIN_CLASS_VIDEO_EFFECT;
  effect_record.abi_major = QCORE_PLUGIN_ABI_MAJOR;
  effect_record.abi_minor = QCORE_PLUGIN_ABI_MINOR;
  effect_record.builtin = true;
  return registry.add_builtin(effect_record, nullptr, &kExposureEffect);
}

}  // namespace qcore::plugin
