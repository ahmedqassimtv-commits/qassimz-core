#include "first_frame_win32.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>

#include <windows.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
#include <libswscale/swscale.h>
}

#include "codec_runtime.hpp"
#include "qcore/error.hpp"
#include "qcore/image/png.hpp"
#include "qcore/ipc/first_frame.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/resource.hpp"
#include "qcore/win32_handle.hpp"

namespace qassimz::worker {
namespace {

using clock_type = std::chrono::steady_clock;

struct input_reader {
  HANDLE file;
  std::int64_t size;
  clock_type::time_point deadline;
};

int should_interrupt(void* context) noexcept {
  return clock_type::now() >= static_cast<input_reader*>(context)->deadline ? 1 : 0;
}

int read_source(void* context, std::uint8_t* buffer, int requested) noexcept {
  if (requested <= 0 || should_interrupt(context) != 0) {
    return AVERROR(EIO);
  }
  DWORD count = 0;
  if (::ReadFile(static_cast<input_reader*>(context)->file, buffer,
                 static_cast<DWORD>(requested), &count, nullptr) == FALSE) {
    return AVERROR(EIO);
  }
  return count == 0U ? AVERROR_EOF : static_cast<int>(count);
}

// avio_seek passes the origin as a bare int. A scoped enum keeps the offset
// and the origin from being interchangeable here; the FFmpeg callback type is
// restored once, at the ABI boundary where the pointer is installed. The
// fixed underlying type matters: it makes every int value avio_seek can pass
// - an origin, AVSEEK_SIZE, either of them with AVSEEK_FORCE - a valid value
// of the enum rather than an out-of-range conversion.
enum class seek_origin : std::uint32_t {
  set = 0,
  current = 1,
  end = 2,
  size = AVSEEK_SIZE,
  forced_size = AVSEEK_SIZE | AVSEEK_FORCE,
};

using avio_seek_callback = std::int64_t (*)(void*, std::int64_t, int);

std::int64_t seek_source(void* context, std::int64_t offset, seek_origin origin) noexcept {
  auto& input = *static_cast<input_reader*>(context);
  const int raw = static_cast<int>(origin) & ~AVSEEK_FORCE;
  if (raw == AVSEEK_SIZE) {
    return input.size;
  }
  if (should_interrupt(context) != 0) {
    return AVERROR(EIO);
  }
  DWORD where = FILE_BEGIN;
  switch (raw) {
    case SEEK_SET: break;
    case SEEK_CUR: where = FILE_CURRENT; break;
    case SEEK_END: where = FILE_END; break;
    default: return AVERROR(EINVAL);
  }
  LARGE_INTEGER distance{};
  LARGE_INTEGER result{};
  distance.QuadPart = offset;
  if (::SetFilePointerEx(input.file, distance, &result, where) == FALSE) {
    return AVERROR(EIO);
  }
  return result.QuadPart;
}

int refuse_secondary_input(AVFormatContext*, AVIOContext**, const char*, int,
                           AVDictionary**) noexcept {
  return AVERROR(EPERM);
}

// A grant carries handle values as integers so they can travel in the IPC
// payload; this is the one place they become HANDLEs again.
HANDLE handle_from_grant(std::uint64_t value) noexcept {
  HANDLE handle = INVALID_HANDLE_VALUE;
  static_assert(sizeof(handle) == sizeof(value), "handle and grant widths differ");
  std::memcpy(static_cast<void*>(&handle), static_cast<const void*>(&value),
              sizeof handle);
  return handle;
}

template <typename Function>
Function codec_export(void* module, const char* name) {
  return reinterpret_cast<Function>(::GetProcAddress(static_cast<HMODULE>(module), name));
}

qcore::error frame_error(const char* reason) {
  return qcore::make_error(qcore::ipc::errors::kIpcHandlerFailed, reason, "first-frame");
}

struct decoded_png {
  qcore::ipc::first_frame_reply header;
  std::vector<std::uint8_t> bytes;
};

qcore::result<decoded_png> decode_png_frame(codec_modules modules, input_reader& input) {
  using result_type = qcore::result<decoded_png>;
  const auto allocate = codec_export<decltype(&av_malloc)>(modules.avutil, "av_malloc");
  const auto free = codec_export<decltype(&av_free)>(modules.avutil, "av_free");
  const auto new_frame = codec_export<decltype(&av_frame_alloc)>(modules.avutil, "av_frame_alloc");
  const auto free_frame = codec_export<decltype(&av_frame_free)>(modules.avutil, "av_frame_free");
  const auto new_io = codec_export<decltype(&avio_alloc_context)>(modules.avformat, "avio_alloc_context");
  const auto free_io = codec_export<decltype(&avio_context_free)>(modules.avformat, "avio_context_free");
  const auto new_format = codec_export<decltype(&avformat_alloc_context)>(modules.avformat, "avformat_alloc_context");
  const auto free_format = codec_export<decltype(&avformat_free_context)>(modules.avformat, "avformat_free_context");
  const auto open_format = codec_export<decltype(&avformat_open_input)>(modules.avformat, "avformat_open_input");
  const auto close_format = codec_export<decltype(&avformat_close_input)>(modules.avformat, "avformat_close_input");
  const auto find_format = codec_export<decltype(&av_find_input_format)>(modules.avformat, "av_find_input_format");
  const auto read_packet = codec_export<decltype(&av_read_frame)>(modules.avformat, "av_read_frame");
  const auto find_decoder = codec_export<decltype(&avcodec_find_decoder)>(modules.avcodec, "avcodec_find_decoder");
  const auto new_decoder = codec_export<decltype(&avcodec_alloc_context3)>(modules.avcodec, "avcodec_alloc_context3");
  const auto import_params = codec_export<decltype(&avcodec_parameters_to_context)>(modules.avcodec, "avcodec_parameters_to_context");
  const auto open_decoder = codec_export<decltype(&avcodec_open2)>(modules.avcodec, "avcodec_open2");
  const auto free_decoder = codec_export<decltype(&avcodec_free_context)>(modules.avcodec, "avcodec_free_context");
  const auto new_packet = codec_export<decltype(&av_packet_alloc)>(modules.avcodec, "av_packet_alloc");
  const auto free_packet = codec_export<decltype(&av_packet_free)>(modules.avcodec, "av_packet_free");
  const auto unref_packet = codec_export<decltype(&av_packet_unref)>(modules.avcodec, "av_packet_unref");
  const auto send_packet = codec_export<decltype(&avcodec_send_packet)>(modules.avcodec, "avcodec_send_packet");
  const auto take_frame = codec_export<decltype(&avcodec_receive_frame)>(modules.avcodec, "avcodec_receive_frame");
  const auto new_scaler = codec_export<decltype(&sws_getContext)>(modules.swscale, "sws_getContext");
  const auto free_scaler = codec_export<decltype(&sws_freeContext)>(modules.swscale, "sws_freeContext");
  const auto scale = codec_export<decltype(&sws_scale)>(modules.swscale, "sws_scale");
  const auto coefficients = codec_export<decltype(&sws_getCoefficients)>(modules.swscale, "sws_getCoefficients");
  const auto color = codec_export<decltype(&sws_setColorspaceDetails)>(modules.swscale, "sws_setColorspaceDetails");
  if (!allocate || !free || !new_frame || !free_frame || !new_io || !free_io ||
      !new_format || !free_format || !open_format || !close_format || !find_format || !read_packet ||
      !find_decoder || !new_decoder || !import_params || !open_decoder || !free_decoder ||
      !new_packet || !free_packet || !unref_packet || !send_packet || !take_frame ||
      !new_scaler || !free_scaler || !scale || !coefficients || !color) {
    return result_type::err(frame_error("missing first-frame codec export"));
  }
  constexpr int buffer_size = 32768;
  auto* buffer = static_cast<std::uint8_t*>(allocate(buffer_size));
  if (!buffer) {
    return result_type::err(frame_error("could not allocate file input buffer"));
  }
  auto* io = new_io(buffer, buffer_size, 0, &input, read_source, nullptr,
                    reinterpret_cast<avio_seek_callback>(&seek_source));
  if (!io) {
    free(buffer);
    return result_type::err(frame_error("could not create file input"));
  }
  const qcore::scope_exit close_io([&io, free_io, free]() noexcept {
    free(io->buffer);
    io->buffer = nullptr;
    free_io(&io);
  });
  auto* format = new_format();
  if (!format) {
    return result_type::err(frame_error("could not allocate MP4 demuxer"));
  }
  bool opened = false;
  const qcore::scope_exit cleanup_format([&format, &opened, close_format, free_format]() noexcept {
    if (opened) {
      close_format(&format);
    } else {
      free_format(format);
    }
  });
  format->pb = io;
  format->flags |= AVFMT_FLAG_CUSTOM_IO;
  format->interrupt_callback = {should_interrupt, &input};
  format->io_open = refuse_secondary_input;
  format->max_streams = 16;
  format->probesize = 1024LL * 1024LL;
  const auto* mp4 = find_format("mov");
  if (!mp4 || open_format(&format, nullptr, mp4, nullptr) < 0) {
    return result_type::err(frame_error("selected file is not a supported MP4"));
  }
  opened = true;
  unsigned int video = 0;
  const AVCodecParameters* params = nullptr;
  for (; video < format->nb_streams; ++video) {
    const auto* candidate = format->streams[video]->codecpar;
    if (candidate->codec_type == AVMEDIA_TYPE_VIDEO && candidate->codec_id == AV_CODEC_ID_H264 &&
        (format->streams[video]->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0) {
      params = candidate;
      break;
    }
  }
  constexpr auto max_dimension = static_cast<int>(qcore::ipc::kFirstFrameMaxDimension);
  if (!params || params->width <= 0 || params->height <= 0 ||
      params->width > max_dimension || params->height > max_dimension) {
    return result_type::err(frame_error("no supported H.264 video stream within preview bounds"));
  }
  const auto* decoder_type = find_decoder(AV_CODEC_ID_H264);
  auto* decoder = decoder_type ? new_decoder(decoder_type) : nullptr;
  if (!decoder) {
    return result_type::err(frame_error("could not allocate H.264 decoder"));
  }
  const qcore::scope_exit cleanup_decoder([&decoder, free_decoder]() noexcept { free_decoder(&decoder); });
  if (import_params(decoder, params) < 0) {
    return result_type::err(frame_error("could not initialize H.264 parameters"));
  }
  decoder->max_pixels = static_cast<std::int64_t>(max_dimension) * max_dimension;
  decoder->thread_count = 1;
  if (open_decoder(decoder, decoder_type, nullptr) < 0) {
    return result_type::err(frame_error("could not open H.264 decoder"));
  }
  auto* packet = new_packet();
  const qcore::scope_exit cleanup_packet([&packet, free_packet]() noexcept { free_packet(&packet); });
  auto* frame = new_frame();
  const qcore::scope_exit cleanup_frame([&frame, free_frame]() noexcept { free_frame(&frame); });
  if (!packet || !frame) {
    return result_type::err(frame_error("could not allocate decode buffers"));
  }
  bool received = false;
  constexpr int packet_limit = 4096;
  for (int step = 0; step < packet_limit && should_interrupt(&input) == 0; ++step) {
    const int read = read_packet(format, packet);
    if (read < 0 && read != AVERROR_EOF) {
      break;
    }
    const bool done = read == AVERROR_EOF;
    if (!done && packet->stream_index != static_cast<int>(video)) {
      unref_packet(packet);
      continue;
    }
    const int sent = send_packet(decoder, done ? nullptr : packet);
    unref_packet(packet);
    if (sent < 0 && sent != AVERROR(EAGAIN)) {
      break;
    }
    const int taken = take_frame(decoder, frame);
    if (taken >= 0) {
      received = true;
      break;
    }
    if (done || taken != AVERROR(EAGAIN)) {
      break;
    }
  }
  if (!received || frame->width <= 0 || frame->height <= 0 ||
      frame->width > max_dimension || frame->height > max_dimension ||
      frame->format != AV_PIX_FMT_YUV420P) {
    return result_type::err(frame_error("no supported 8-bit 4:2:0 first frame within preview bounds"));
  }
  auto* scaler = new_scaler(frame->width, frame->height, AV_PIX_FMT_YUV420P,
                            frame->width, frame->height, AV_PIX_FMT_RGB24,
                            SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (!scaler) {
    return result_type::err(frame_error("could not initialize preview color conversion"));
  }
  const qcore::scope_exit cleanup_scaler([scaler, free_scaler]() noexcept { free_scaler(scaler); });
  const int matrix = frame->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_ITU601;
  const int* table = coefficients(matrix);
  if (!table || color(scaler, table, frame->color_range == AVCOL_RANGE_JPEG ? 1 : 0,
                      table, 1, 0, 1 << 16, 1 << 16) < 0) {
    return result_type::err(frame_error("could not set preview color coefficients"));
  }
  qcore::image::image_document image;
  image.width = static_cast<std::uint32_t>(frame->width);
  image.height = static_cast<std::uint32_t>(frame->height);
  auto& layer = image.layers.emplace_back();
  layer.width = image.width;
  layer.height = image.height;
  layer.channel_count = 3;
  const int stride = frame->width * 3;
  const auto pixel_bytes = static_cast<std::size_t>(stride) * image.height;
  // Space for swscale's vectorized tail writes.
  layer.pixels.resize(pixel_bytes + AV_INPUT_BUFFER_PADDING_SIZE);
  const std::array<std::uint8_t*, 4> rgb{layer.pixels.data(), nullptr, nullptr, nullptr};
  const std::array<int, 4> strides{stride, 0, 0, 0};
  if (scale(scaler, frame->data, frame->linesize, 0, frame->height,
            rgb.data(), strides.data()) != frame->height) {
    return result_type::err(frame_error("preview color conversion failed"));
  }
  layer.pixels.resize(pixel_bytes);
  auto png = qcore::image::encode_png(image);
  if (!png.has_value()) {
    return result_type::err(png.error());
  }
  auto png_bytes = std::move(png).take_value();
  if (png_bytes.empty() || png_bytes.size() > qcore::ipc::kFirstFrameOutputCapacity) {
    return result_type::err(frame_error("preview PNG exceeds the output section"));
  }
  const auto png_size = static_cast<std::uint32_t>(png_bytes.size());
  return result_type::ok({{image.width, image.height, png_size}, std::move(png_bytes)});
}

}  // namespace

qcore::result<std::vector<std::uint8_t>> decode_first_frame_request_impl(
    const std::vector<std::uint8_t>& payload) {
  using result_type = qcore::result<std::vector<std::uint8_t>>;
  const auto grant = qcore::ipc::parse_first_frame_grant(payload);
  if (!grant) {
    return result_type::err(frame_error("invalid first-frame capability descriptor"));
  }
  const qcore::unique_handle file(handle_from_grant(grant->input_handle));
  const qcore::unique_handle section(handle_from_grant(grant->output_section));
  // REG-264: the worker cannot walk the path's ancestors inside the container,
  // so what it proves is what it was actually handed: a regular file, not a
  // directory and not a reparse point. The host proved the path; the worker
  // refuses a handle that is not what it was promised.
  FILE_ATTRIBUTE_TAG_INFO attributes{};
  if (::GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo,
                                     &attributes, sizeof(attributes)) == FALSE) {
    return result_type::err(frame_error("first-frame input handle is not inspectable"));
  }
  if ((attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return result_type::err(frame_error("first-frame input handle is a reparse point"));
  }
  if ((attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return result_type::err(frame_error("first-frame input handle is a directory"));
  }
  LARGE_INTEGER size{};
  if (::GetFileType(file.get()) != FILE_TYPE_DISK || ::GetFileSizeEx(file.get(), &size) == FALSE ||
      size.QuadPart <= 0 || static_cast<std::uint64_t>(size.QuadPart) > qcore::ipc::kFirstFrameMaxInput) {
    return result_type::err(frame_error("first-frame input is not a bounded local file"));
  }
  input_reader input{file.get(), size.QuadPart, clock_type::now() + std::chrono::seconds{3}};
  std::optional<decoded_png> decoded;
  const auto loaded = with_packaged_codec_runtime([&decoded, &input](codec_modules modules) {
    auto frame = decode_png_frame(modules, input);
    if (!frame.has_value()) {
      return qcore::result<void>::err(frame.error());
    }
    decoded = std::move(frame).take_value();
    return qcore::result<void>::ok();
  });
  if (!loaded.has_value()) {
    return result_type::err(loaded.error());
  }
  if (!decoded) {
    return result_type::err(frame_error("codec did not produce a result"));
  }
  void* view = ::MapViewOfFile(section.get(), FILE_MAP_WRITE, 0, 0, decoded->header.png_size);
  if (!view) {
    return result_type::err(frame_error("could not map the first-frame output section"));
  }
  const qcore::scope_exit unmap([view]() noexcept { ::UnmapViewOfFile(view); });
  std::memcpy(view, decoded->bytes.data(), decoded->bytes.size());
  const auto reply = qcore::ipc::encode_first_frame_reply(decoded->header);
  return result_type::ok(std::vector<std::uint8_t>(reply.begin(), reply.end()));
}

qcore::result<std::vector<std::uint8_t>> decode_first_frame_request(
    const std::vector<std::uint8_t>& payload) {
  // The router answers the host with the fixed string "handler_failed", by
  // design, so a handler's own reason never crosses the wire. This line is
  // therefore the only account of why a decode failed; the host captures the
  // worker's stderr to a file (REG-264) and the staged smoke prints it on
  // failure. Run 49273908444 showed the cost of not having it: the host logged
  // "peer_code=1008 peer_message=handler_failed" and nothing else, which names
  // no cause at all.
  auto outcome = decode_first_frame_request_impl(payload);
  if (!outcome.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: first frame: %s\n",
                 outcome.error().message.c_str());
    std::fflush(stderr);
  }
  return outcome;
}

}  // namespace qassimz::worker
