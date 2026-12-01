// qcore::ipc framing — length-prefixed wire encoding and the strict
// incremental decoder (Phase 4, Step 1: pure logic).
//
// A frame is: u32 LE frame_len (bytes after the length field) + envelope
// bytes. The decoder is incremental: feed() consumes a byte chunk and
// returns every complete envelope decoded so far. A partial frame is
// buffered silently until its remaining bytes arrive. The first
// structural violation (bad magic, unsupported version, oversize, bad
// envelope) fails the whole feed — the decoded frames from a corrupt
// stream are NOT trusted, the buffer is discarded, and the caller must
// treat the channel as broken and drop the connection.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/result.hpp"

namespace qcore::ipc {

// Encodes one envelope into wire bytes. Validates the envelope first:
// version must be kIpcProtocolVersion, kind must be a known value,
// reserved flag bits must be 0, type must be 1..128 bytes, and the
// frame must fit within options.max_frame_bytes. Any violation returns
// err() (kInvalidArgument, or kIpcFrameTooLarge for an oversize frame).
// Payload contents are never logged.
qcore::result<std::vector<std::uint8_t>> encode_frame(
    const envelope& message, const ipc_options& options = {});

// Strict incremental decoder. feed() returns the complete envelopes
// decoded from the stream so far (possibly empty when only a partial
// frame arrived).
//
// Failure latch: the first structural violation (bad magic,
// unsupported version, oversize, bad envelope) LATCHES the failure.
// The decoder stores that first error verbatim (code + message),
// discards the buffered bytes, and every later feed() returns the
// stored error unchanged and buffers nothing — error kinds stay
// distinguishable (oversize vs bad magic vs ...) instead of
// flattening into one generic failure. reset() is the ONLY way out
// of the latched state. Caller errors that judge no stream bytes
// (null data, invalid options) do not latch; while latched, the
// stored error takes precedence over them.
class frame_decoder {
 public:
  explicit frame_decoder(ipc_options options = {});

  qcore::result<std::vector<envelope>> feed(const std::uint8_t* data,
                                            std::size_t size);
  qcore::result<std::vector<envelope>> feed(
      const std::vector<std::uint8_t>& bytes);

  // Bytes buffered for an incomplete frame (0 when idle, and always 0
  // while the failure latch is set).
  std::size_t buffered_bytes() const noexcept { return buffer_.size(); }

  // Drops any buffered partial frame and clears the failure latch.
  // options_ is preserved. This is the only way out of the latched
  // failed state.
  void reset() noexcept {
    buffer_.clear();
    latched_error_.reset();
  }

 private:
  // Latches `error` as the decoder's failed state and returns it.
  qcore::result<std::vector<envelope>> fail(qcore::error error);

  ipc_options options_;
  std::vector<std::uint8_t> buffer_;
  std::optional<qcore::error> latched_error_;
};

}  // namespace qcore::ipc
