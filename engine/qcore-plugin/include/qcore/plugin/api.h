// qcore plugin ABI v1 — the one public header a third-party plugin compiles
// against (ORDER 65 section 3.4, item 5 / Stage F).
//
// C linkage, plain data structs only: no C++ types, no exceptions, no STL
// containers, no callbacks into the host in v1. A plugin is a DLL that
// includes this header and nothing else from qcore, so every declaration
// below must stand on the C standard library alone.
//
// The host never calls an entry point before it has read the metadata
// (ORDER 65 section 3.3): a plugin is refused without executing its code when
// its metadata is missing, its `struct_size` is smaller than this header's, or
// its `abi_major` is not 1.
//
// Error convention: every function that returns int32_t returns QCORE_PLUGIN_OK
// (0) on success and a negative code on refusal. No exception may cross the
// boundary and none may be thrown inside `render`; a plugin that cannot
// continue returns a negative code and the host unloads it.
//
// Threading contract, stated here because it is part of the ABI:
//   - `probe` is called concurrently and must be reentrant and cheap. It must
//     not mutate anything a second call could observe.
//   - `render` is called on any one worker thread, never twice at once for the
//     same instance.
//   - `describe` is called once before any `render` and may allocate.
//
// Buffer ownership: the host passes an allocator pair in `open` and `render`.
// A plugin may not allocate an output buffer with malloc and hand it across the
// boundary; it asks the host allocator, and the host owns and frees the result.
#ifndef QCORE_PLUGIN_API_H
#define QCORE_PLUGIN_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ABI version this header describes. A host reads `abi_major` from the
// metadata and refuses anything but 1 (ORDER 65 section 3.3 step 3).
#define QCORE_PLUGIN_ABI_MAJOR 1u
#define QCORE_PLUGIN_ABI_MINOR 0u

// Export decoration. A plugin defines QCORE_PLUGIN_BUILD before it includes
// this header so its entry points leave the module; a host that resolves them
// with GetProcAddress / dlsym needs no import declaration.
#if defined(_WIN32)
#if defined(QCORE_PLUGIN_BUILD)
#define QCORE_PLUGIN_EXPORT __declspec(dllexport)
#else
#define QCORE_PLUGIN_EXPORT
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define QCORE_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define QCORE_PLUGIN_EXPORT
#endif

// Class bits carried in `qcore_plugin_metadata_v1::class_mask`. v1 hosts two
// classes (ORDER 65 section 3.2); every other family in the dossier waits for
// the subsystem it needs (section 3.5).
#define QCORE_PLUGIN_CLASS_IMPORTER 0x1u
#define QCORE_PLUGIN_CLASS_VIDEO_EFFECT 0x2u
#define QCORE_PLUGIN_CLASS_ALL_V1 \
  (QCORE_PLUGIN_CLASS_IMPORTER | QCORE_PLUGIN_CLASS_VIDEO_EFFECT)

// Metadata flags. No flag is defined in v1; the field exists so a later
// version can add one without moving a field.
#define QCORE_PLUGIN_FLAG_NONE 0u

// The largest byte prefix the host hands to an importer's `probe` and `open`.
// The same bound qcore-image uses for identification (ORDER 65 section 3.4).
#define QCORE_PLUGIN_HEAD_BYTES_MAX 65536u

// Return codes. Negative is a refusal, 0 is success; the meaning of each code
// is fixed here so a host log can name the failure without a table.
#define QCORE_PLUGIN_OK 0
#define QCORE_PLUGIN_ERR_INVALID_ARGUMENT (-1)
#define QCORE_PLUGIN_ERR_UNSUPPORTED (-2)
#define QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL (-3)
#define QCORE_PLUGIN_ERR_IO (-4)
#define QCORE_PLUGIN_ERR_INTERNAL (-5)

// Frame formats in v1: 8-bit and 16-bit RGBA only (ORDER 65 section 3.4). The
// values are the same numbers qcore::media::pixel_format uses, so the boundary
// needs no mapping table.
#define QCORE_PLUGIN_FORMAT_RGBA8 0u
#define QCORE_PLUGIN_FORMAT_RGBA16 1u

// How sure `probe` is that the bytes are its format. The host treats anything
// above QCORE_PLUGIN_CONFIDENCE_NO as a claim, and a tie is resolved by load
// order, which is deterministic (ORDER 65 section 3.3).
// A one-byte value, declared as a typedef rather than an enum because this
// header must also compile as C, and C has no way to state an enum's underlying
// type before C23. The four values are fixed here; `probe` returns one of them.
typedef uint8_t qcore_plugin_confidence;
#define QCORE_PLUGIN_CONFIDENCE_NO ((qcore_plugin_confidence)0)
#define QCORE_PLUGIN_CONFIDENCE_WEAK ((qcore_plugin_confidence)1)
#define QCORE_PLUGIN_CONFIDENCE_LIKELY ((qcore_plugin_confidence)2)
#define QCORE_PLUGIN_CONFIDENCE_CERTAIN ((qcore_plugin_confidence)3)

// Exported as `qcore_plugin_metadata`. The host reads this before it resolves
// any other export, so a refused plugin's code never runs.
typedef struct qcore_plugin_metadata_v1 {
  uint32_t struct_size;  // sizeof(qcore_plugin_metadata_v1) as the plugin built it
  uint32_t abi_major;    // QCORE_PLUGIN_ABI_MAJOR; the host refuses anything else
  uint32_t abi_minor;
  const char* id;        // stable, non-empty, unique; the registry key
  const char* name;      // display name
  const char* version;   // the plugin's own version string
  uint32_t class_mask;   // QCORE_PLUGIN_CLASS_* bits
  uint32_t flags;        // QCORE_PLUGIN_FLAG_NONE in v1
} qcore_plugin_metadata_v1;

// Host-owned allocation, passed in `open` and `render`. `alloc` returns null on
// failure; the host frees every block a plugin obtained this way.
typedef struct qcore_plugin_allocator_v1 {
  uint32_t struct_size;
  void* user;
  void* (*alloc)(void* user, size_t bytes);
  void (*free)(void* user, void* block);
} qcore_plugin_allocator_v1;

// One frame's buffer, the shape the host and the plugin agree on. `stride` is
// the byte distance between the first bytes of two rows; `data_bytes` is the
// size of the buffer `data` points at.
typedef struct qcore_plugin_frame_desc {
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t format;  // QCORE_PLUGIN_FORMAT_RGBA8 or QCORE_PLUGIN_FORMAT_RGBA16
  uint8_t* data;
  size_t data_bytes;
} qcore_plugin_frame_desc;

// One declared effect parameter. `control` is a host-defined control number;
// v1 hosts draw every parameter as a slider and treat the number as data.
typedef struct qcore_plugin_param_def {
  uint32_t id;
  uint32_t control;
  double min_value;
  double max_value;
  double default_value;
  const char* name;
  const char* units;
} qcore_plugin_param_def;

// Exported as `qcore_plugin_import` when the class mask names the importer
// class. The host checks `struct_size` before it reads any function pointer.
typedef struct qcore_plugin_importer_v1 {
  uint32_t struct_size;
  // Confidence that `head` is this importer's format. Reentrant, cheap.
  int32_t (*probe)(const uint8_t* head, size_t head_len);
  // Opens one stream from its byte prefix. On success `*handle` is non-null and
  // `close` releases it. `allocator` is host-owned for the life of the stream.
  int32_t (*open)(const qcore_plugin_allocator_v1* allocator, const uint8_t* head,
                  size_t head_len, void** handle);
  // Fills `out` with a host-owned buffer holding the next frame. The host frees
  // `out->data` through the allocator it passed to `open`.
  int32_t (*read_frame)(void* handle, qcore_plugin_frame_desc* out);
  // Releases a handle from `open`. Safe to call with null.
  void (*close)(void* handle);
} qcore_plugin_importer_v1;

// Exported as `qcore_plugin_effect_video` when the class mask names the video
// effect class. v1 effects carry no instance state: every parameter arrives
// with the render call, so there is no open/close pair.
typedef struct qcore_plugin_effect_v1 {
  uint32_t struct_size;
  // Writes the parameter list into `out`. On entry `*count` is the capacity of
  // `out`; on return it is the number of parameters the effect has. A null
  // `out`, or a capacity smaller than the parameter count, returns
  // QCORE_PLUGIN_ERR_BUFFER_TOO_SMALL with `*count` set, which is how a host
  // asks for the count first.
  int32_t (*describe)(qcore_plugin_param_def* out, uint32_t* count);
  // Transforms `in` into a host-owned `out` buffer of the same dimensions and
  // format. `params` holds one value per declared parameter, in `describe`
  // order.
  int32_t (*render)(const qcore_plugin_allocator_v1* allocator,
                    const qcore_plugin_frame_desc* in, qcore_plugin_frame_desc* out,
                    const double* params, uint32_t param_count);
} qcore_plugin_effect_v1;

// The three entry-point names, so a host and a plugin cannot disagree on a
// spelling. A plugin defines only the ones its class mask names.
#define QCORE_PLUGIN_METADATA_ENTRY "qcore_plugin_metadata"
#define QCORE_PLUGIN_IMPORT_ENTRY "qcore_plugin_import"
#define QCORE_PLUGIN_EFFECT_VIDEO_ENTRY "qcore_plugin_effect_video"

QCORE_PLUGIN_EXPORT const qcore_plugin_metadata_v1* qcore_plugin_metadata(void);
QCORE_PLUGIN_EXPORT const qcore_plugin_importer_v1* qcore_plugin_import(void);
QCORE_PLUGIN_EXPORT const qcore_plugin_effect_v1* qcore_plugin_effect_video(void);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // QCORE_PLUGIN_API_H
