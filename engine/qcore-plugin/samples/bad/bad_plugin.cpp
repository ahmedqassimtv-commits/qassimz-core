// One deliberately broken plugin source, compiled once per refusal case (ORDER
// 65 Stage F). Each build defines exactly one QCORE_BAD_* macro and the file
// produces the plugin that the named refusal must reject:
//
//   QCORE_BAD_NO_METADATA     exports no qcore_plugin_metadata
//   QCORE_BAD_ABI2            abi_major 2
//   QCORE_BAD_SMALL_STRUCT    metadata struct_size below v1
//   QCORE_BAD_EMPTY_ID        empty id
//   QCORE_BAD_NO_CLASS        class mask names no v1 class
//   QCORE_BAD_MISSING_ENTRY   names the importer class, exports no importer
//   QCORE_BAD_ERROR_RENDER    a valid effect whose render always refuses
#define QCORE_PLUGIN_BUILD 1
#include "qcore/plugin/api.h"

#include <stddef.h>
#include <stdint.h>

namespace {

int32_t ok_describe(qcore_plugin_param_def* out, uint32_t* count) {
  if (count == nullptr) {
    return QCORE_PLUGIN_ERR_INVALID_ARGUMENT;
  }
  if (out == nullptr || *count < 1U) {
    *count = 1U;
    return QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL;
  }
  out[0].id = 1U;
  out[0].control = 1U;
  out[0].min_value = 0.0;
  out[0].max_value = 1.0;
  out[0].default_value = 0.0;
  out[0].name = "Gain";
  out[0].units = "";
  *count = 1U;
  return QCORE_PLUGIN_OK;
}

int32_t refusing_render(const qcore_plugin_allocator_v1* allocator,
                        const qcore_plugin_frame_desc* in,
                        qcore_plugin_frame_desc* out, const double* params,
                        uint32_t param_count) {
  (void)allocator;
  (void)in;
  (void)out;
  (void)params;
  (void)param_count;
  return QCORE_PLUGIN_ERR_UNSUPPORTED;
}

int32_t never_called_probe(const uint8_t* head, size_t head_len) {
  (void)head;
  (void)head_len;
  return QCORE_PLUGIN_CONFIDENCE_NO;
}

int32_t never_called_open(const qcore_plugin_allocator_v1* allocator,
                          const uint8_t* head, size_t head_len, void** handle) {
  (void)allocator;
  (void)head;
  (void)head_len;
  (void)handle;
  return QCORE_PLUGIN_ERR_UNSUPPORTED;
}

int32_t never_called_read(void* handle, qcore_plugin_frame_desc* out) {
  (void)handle;
  (void)out;
  return QCORE_PLUGIN_ERR_UNSUPPORTED;
}

void never_called_close(void* handle) { (void)handle; }

#if defined(QCORE_BAD_ABI2)
constexpr uint32_t kAbiMajor = 2U;
#else
constexpr uint32_t kAbiMajor = QCORE_PLUGIN_ABI_MAJOR;
#endif

#if defined(QCORE_BAD_EMPTY_ID)
constexpr const char* kId = "";
#else
constexpr const char* kId = "bad.plugin";
#endif

#if defined(QCORE_BAD_NO_CLASS)
constexpr uint32_t kClassMask = 0U;
#elif defined(QCORE_BAD_MISSING_ENTRY)
constexpr uint32_t kClassMask = QCORE_PLUGIN_CLASS_IMPORTER;
#else
constexpr uint32_t kClassMask = QCORE_PLUGIN_CLASS_VIDEO_EFFECT;
#endif

#if defined(QCORE_BAD_SMALL_STRUCT)
constexpr uint32_t kStructSize = 8U;
#else
constexpr uint32_t kStructSize = sizeof(qcore_plugin_metadata_v1);
#endif

[[maybe_unused]] const qcore_plugin_metadata_v1 kMetadata = {
    kStructSize, kAbiMajor, QCORE_PLUGIN_ABI_MINOR, kId, "Bad plugin", "0.0.0",
    kClassMask, QCORE_PLUGIN_FLAG_NONE};

[[maybe_unused]] const qcore_plugin_effect_v1 kEffect = {sizeof(qcore_plugin_effect_v1),
                                        &ok_describe, &refusing_render};

[[maybe_unused]] const qcore_plugin_importer_v1 kImporter = {
    sizeof(qcore_plugin_importer_v1), &never_called_probe, &never_called_open,
    &never_called_read, &never_called_close};

}  // namespace

extern "C" {

#if !defined(QCORE_BAD_NO_METADATA)
QCORE_PLUGIN_EXPORT const qcore_plugin_metadata_v1* qcore_plugin_metadata(void) {
  return &kMetadata;
}
#endif

#if defined(QCORE_BAD_ERROR_RENDER)
QCORE_PLUGIN_EXPORT const qcore_plugin_effect_v1* qcore_plugin_effect_video(void) {
  return &kEffect;
}
#endif

#if !defined(QCORE_BAD_MISSING_ENTRY) && defined(QCORE_BAD_NO_CLASS)
QCORE_PLUGIN_EXPORT const qcore_plugin_importer_v1* qcore_plugin_import(void) {
  return &kImporter;
}
#endif

}  // extern "C"
