// GTest suite for qcore::ipc framing fuzz (Phase 04, Step 2).
//
// Deterministic by construction: a std::mt19937_64 seeded through
// std::seed_seq from a fixed constant drives every input — no time,
// no random_device, no environment. 10,000
// inputs feed frame_decoder::feed (pure random bytes alternating with
// mutated valid frames, delivered in random chunks), so the run is
// bit-for-bit reproducible on every machine and runs under
// ASan+UBSan like every other ipc test.
//
// Determinism note: only the engine's RAW output (rng()) is used,
// with plain arithmetic (modulo / shifts) to derive sizes and bytes.
// std::uniform_int_distribution is deliberately NOT used — its
// algorithm is implementation-defined, so it would differ between
// libstdc++ and MSVC STL. The mt19937_64 raw sequence is fully
// specified by the standard, so the same seed yields the same inputs
// on Linux and on the Windows CI runner.
#include "gtest/gtest.h"

#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "qcore/ipc/framing.hpp"
#include "qcore/ipc/protocol.hpp"

namespace {

using namespace qcore::ipc;

// Fixed seed: the run is bit-for-bit reproducible on every machine.
constexpr std::uint64_t kFuzzSeed = 20261130ULL;
constexpr int kFuzzInputs = 10000;
constexpr int kFuzzDeterminismInputs = 1000;

// Deterministic engine: seeded through std::seed_seq from the fixed
// constant, so the run is reproducible on every machine (seed_seq's
// output is fully specified by the standard) without seeding the
// engine directly from an integer constant.
std::mt19937_64 MakeFuzzRng() {
  const std::seed_seq::result_type low =
      static_cast<std::seed_seq::result_type>(kFuzzSeed & 0xFFFFFFFFU);
  const std::seed_seq::result_type high =
      static_cast<std::seed_seq::result_type>(kFuzzSeed >> 32U);
  std::seed_seq sequence{low, high};
  return std::mt19937_64(sequence);
}

std::vector<std::uint8_t> RandomBytes(std::mt19937_64& rng,
                                      std::size_t size) {
  std::vector<std::uint8_t> bytes;
  bytes.reserve(size);
  for (std::size_t i = 0; i < size; ++i) {
    bytes.push_back(static_cast<std::uint8_t>((rng() >> 32U) & 0xFFU));
  }
  return bytes;
}

// Builds a valid frame (random kind / type / payload), then flips 1..3
// bytes at random positions — a near-valid input that exercises the
// strict validation paths (magic, version, kind, flags, lengths).
std::vector<std::uint8_t> MutatedValidFrame(std::mt19937_64& rng) {
  envelope message;
  message.kind =
      static_cast<message_kind>(1 + static_cast<std::uint8_t>(rng() % 5U));
  const std::size_t type_len = 1 + static_cast<std::size_t>(rng() % 16U);
  message.type.reserve(type_len);
  for (std::size_t i = 0; i < type_len; ++i) {
    message.type.push_back(
        static_cast<char>('a' + static_cast<int>(rng() % 26U)));
  }
  message.payload =
      RandomBytes(rng, static_cast<std::size_t>(rng() % 64U));
  auto encoded = encode_frame(message);
  if (!encoded.has_value()) {
    return RandomBytes(rng, 32);
  }
  std::vector<std::uint8_t> bytes = std::move(encoded).take_value();
  const std::size_t flips = 1 + static_cast<std::size_t>(rng() % 3U);
  for (std::size_t i = 0; i < flips; ++i) {
    const std::size_t at =
        static_cast<std::size_t>(rng() % bytes.size());
    bytes[at] = static_cast<std::uint8_t>(bytes[at] ^ 0xFFU);
  }
  return bytes;
}

// The only error codes frame_decoder::feed can return.
bool IsDecoderError(int code) {
  return code == errors::kIpcBadMagic ||
         code == errors::kIpcUnsupportedVersion ||
         code == errors::kIpcFrameTooLarge ||
         code == errors::kIpcBadEnvelope;
}

// Structural invariants every successfully decoded envelope must hold.
void CheckDecoded(const std::vector<envelope>& decoded) {
  for (const envelope& message : decoded) {
    EXPECT_EQ(message.version, kIpcProtocolVersion);
    EXPECT_GE(message.kind, message_kind::handshake);
    EXPECT_LE(message.kind, message_kind::heartbeat);
    EXPECT_EQ(message.flags & kFlagReservedMask, 0);
    EXPECT_GE(message.type.size(), 1U);
    EXPECT_LE(message.type.size(), kMaxTypeLength);
  }
}

void RunA44StructuredGeneratorCoverage();

TEST(FramingFuzz, TenThousandFixedSeedInputs) {
  std::mt19937_64 rng = MakeFuzzRng();
  frame_decoder decoder;
  std::size_t decoded_total = 0;
  std::size_t error_total = 0;
  for (int i = 0; i < kFuzzInputs; ++i) {
    // Alternate the generators: even inputs are pure random bytes,
    // odd inputs are mutated valid frames.
    std::vector<std::uint8_t> input;
    if (i % 2 == 0) {
      input = RandomBytes(rng, static_cast<std::size_t>(rng() % 129U));
    } else {
      input = MutatedValidFrame(rng);
    }
    // Deliver in 1..3 random chunks: the incremental path must behave
    // exactly like a single feed.
    const std::size_t chunks = 1 + static_cast<std::size_t>(rng() % 3U);
    std::size_t offset = 0;
    for (std::size_t c = 0; c < chunks && offset < input.size(); ++c) {
      const std::size_t remaining = input.size() - offset;
      std::size_t take = remaining;
      if (c + 1 < chunks) {
        take = 1 + static_cast<std::size_t>(rng() % remaining);
      }
      const auto fed = decoder.feed(input.data() + offset, take);
      offset += take;
      if (!fed.has_value()) {
        // A structural violation: the decoder rejects the stream.
        // The code must be one of the decoder's own errors, and the
        // decoder recovers after reset() for the next input.
        EXPECT_TRUE(IsDecoderError(fed.error().code))
            << "input " << i << " code " << fed.error().code;
        ++error_total;
        decoder.reset();
        break;
      }
      decoded_total += fed.value().size();
      CheckDecoded(fed.value());
    }
  }
  // Sanity: the fuzz actually exercised both sides — random bytes must
  // have produced rejections, and mutated valid frames must have
  // produced decodes. (Fixed seed: these counts are identical on
  // every platform, so the assertions cannot flake.)
  EXPECT_GT(error_total, 0U);
  EXPECT_GT(decoded_total, 0U);
  RunA44StructuredGeneratorCoverage();
}

TEST(FramingFuzz, SplitFeedIsDeterministic) {
  std::mt19937_64 rng = MakeFuzzRng();
  for (int i = 0; i < kFuzzDeterminismInputs; ++i) {
    std::vector<std::uint8_t> input;
    if (i % 2 == 0) {
      input = RandomBytes(rng, static_cast<std::size_t>(rng() % 129U));
    } else {
      input = MutatedValidFrame(rng);
    }
    // Whole feed.
    frame_decoder whole;
    const auto whole_fed = whole.feed(input);
    // Same input, fed byte-by-byte: the final outcome must match the
    // whole feed exactly (same ok/err, same code, same envelopes).
    // The per-byte feeds are accumulated: each feed returns only the
    // envelopes completed by that byte.
    frame_decoder split;
    std::vector<envelope> split_decoded;
    bool split_failed = false;
    int split_code = 0;
    for (std::size_t offset = 0; offset < input.size(); ++offset) {
      const auto fed = split.feed(input.data() + offset, 1);
      if (!fed.has_value()) {
        split_failed = true;
        split_code = fed.error().code;
        break;
      }
      split_decoded.insert(split_decoded.end(), fed.value().begin(),
                           fed.value().end());
    }
    if (!whole_fed.has_value()) {
      ASSERT_TRUE(split_failed) << "input " << i;
      EXPECT_EQ(split_code, whole_fed.error().code) << "input " << i;
    } else {
      ASSERT_FALSE(split_failed) << "input " << i;
      const std::vector<envelope>& expected = whole_fed.value();
      ASSERT_EQ(split_decoded.size(), expected.size()) << "input " << i;
      for (std::size_t k = 0; k < expected.size(); ++k) {
        EXPECT_EQ(split_decoded[k].version, expected[k].version);
        EXPECT_EQ(split_decoded[k].kind, expected[k].kind);
        EXPECT_EQ(split_decoded[k].flags, expected[k].flags);
        EXPECT_EQ(split_decoded[k].correlation_id,
                  expected[k].correlation_id);
        EXPECT_EQ(split_decoded[k].type, expected[k].type);
        EXPECT_EQ(split_decoded[k].payload, expected[k].payload);
      }
    }
  }
}

// A-44: structured framing fuzz generator with explicit coverage accounting:
//  1) every frame length in [0, 21] (truncated valid frames + random bytes),
//  2) systematic single-byte mutations across every header byte offset,
//  3) multi-frame streams with a corrupted trailing frame,
//  4) coverage table proving every length, header byte, error class, and
//     corrupt-tail stream was actually exercised.
void RunA44StructuredGeneratorCoverage() {
  struct FuzzCoverage {
    std::array<std::size_t, 22> length_hits{};
    // Fixed wire header is 26 bytes (frame_len[0..3], magic[4..7], ver[8],
    // kind[9], flags[10], reserved[11], correlation_id[12..19],
    // type_len[20..21], payload_len[23..26] on a 1-byte-type frame where
    // byte 22 is the 1-byte type). Sweeping [0..26] mutates all 26 fixed
    // header bytes plus the type byte.
    std::array<std::size_t, 27> header_byte_hits{};
    std::size_t bad_magic_hits = 0;
    std::size_t unsupported_version_hits = 0;
    std::size_t frame_too_large_hits = 0;
    std::size_t bad_envelope_hits = 0;
    std::size_t multi_frame_corrupt_tail_hits = 0;
  };

  auto record_error = [](FuzzCoverage& cov, int code) {
    EXPECT_TRUE(IsDecoderError(code)) << "unexpected error code " << code;
    if (code == errors::kIpcBadMagic) {
      ++cov.bad_magic_hits;
    } else if (code == errors::kIpcUnsupportedVersion) {
      ++cov.unsupported_version_hits;
    } else if (code == errors::kIpcFrameTooLarge) {
      ++cov.frame_too_large_hits;
    } else if (code == errors::kIpcBadEnvelope) {
      ++cov.bad_envelope_hits;
    }
  };

  auto feed_short_and_record = [&](const std::vector<std::uint8_t>& input,
                                   FuzzCoverage& cov) {
    frame_decoder dec;
    const auto res = dec.feed(input);
    if (!res.has_value()) {
      record_error(cov, res.error().code);
    } else {
      CheckDecoded(res.value());
    }
    if (input.size() < cov.length_hits.size()) {
      ++cov.length_hits[input.size()];
    }
  };

  auto feed_mutated_header_and_record =
      [&](const std::vector<std::uint8_t>& original,
          const std::vector<std::uint8_t>& mutated, FuzzCoverage& cov) {
        ASSERT_EQ(mutated.size(), original.size());
        std::size_t diff_count = 0;
        std::size_t diff_pos = original.size();
        for (std::size_t i = 0; i < original.size(); ++i) {
          if (mutated[i] != original[i]) {
            ++diff_count;
            diff_pos = i;
          }
        }
        frame_decoder dec;
        const auto res = dec.feed(mutated);
        if (!res.has_value()) {
          record_error(cov, res.error().code);
        } else {
          CheckDecoded(res.value());
        }
        if (diff_count == 1U && diff_pos < cov.header_byte_hits.size()) {
          ++cov.header_byte_hits[diff_pos];
        }
      };

  auto make_valid_frame = [](std::uint64_t corr_id, std::string type,
                             std::vector<std::uint8_t> payload) {
    envelope msg;
    msg.kind = message_kind::request;
    msg.correlation_id = corr_id;
    msg.type = std::move(type);
    msg.payload = std::move(payload);
    auto encoded = encode_frame(msg);
    EXPECT_TRUE(encoded.has_value());
    return std::move(encoded).take_value();
  };

  std::mt19937_64 rng = MakeFuzzRng();
  FuzzCoverage cov;

  const std::vector<std::uint8_t> base_frame =
      make_valid_frame(7, "x", {'o', 'k'});
  ASSERT_GE(base_frame.size(), cov.header_byte_hits.size());

  // 1) Exhaustively cover every length in [0, 21] with both truncated valid
  // frames and random byte sequences.
  for (std::size_t len = 0; len <= 21U; ++len) {
    const std::vector<std::uint8_t> truncated(
        base_frame.begin(),
        base_frame.begin() + static_cast<std::ptrdiff_t>(len));
    feed_short_and_record(truncated, cov);

    const std::vector<std::uint8_t> rand_short = RandomBytes(rng, len);
    feed_short_and_record(rand_short, cov);
  }

  // 2) Systematically mutate every header byte offset with multiple bit
  // patterns; coverage is recorded only for the byte offset that actually
  // differed in the fed buffer.
  constexpr std::array<std::uint8_t, 4> kXorPatterns = {0x01U, 0x0FU, 0x80U,
                                                        0xFFU};
  for (std::size_t pos = 0; pos < cov.header_byte_hits.size(); ++pos) {
    for (const std::uint8_t mask : kXorPatterns) {
      std::vector<std::uint8_t> mutated = base_frame;
      mutated[pos] = static_cast<std::uint8_t>(mutated[pos] ^ mask);
      feed_mutated_header_and_record(base_frame, mutated, cov);
    }
  }

  // 3) Multi-frame streams with corrupted trailing frames (bad magic,
  // unsupported version, oversized length, truncated tail).
  for (std::size_t prefix_count = 1; prefix_count <= 4; ++prefix_count) {
    for (int tail_mode = 0; tail_mode < 4; ++tail_mode) {
      std::vector<std::uint8_t> stream;
      for (std::size_t k = 0; k < prefix_count; ++k) {
        const auto f = make_valid_frame(
            static_cast<std::uint64_t>(k + 1), "worker.ping",
            {static_cast<std::uint8_t>('a' + k)});
        stream.insert(stream.end(), f.begin(), f.end());
      }
      std::vector<std::uint8_t> tail = base_frame;
      if (tail_mode == 0) {
        tail[4] ^= 0xFFU;  // bad magic (bytes 4..7)
      } else if (tail_mode == 1) {
        tail[8] = 99U;  // unsupported version (byte 8)
      } else if (tail_mode == 2) {
        // Oversized frame length prefix (bytes 0..3).
        tail[0] = 0xFFU;
        tail[1] = 0xFFU;
        tail[2] = 0xFFU;
        tail[3] = 0x7FU;
      } else {
        // Invalid message kind (byte 9 = 0).
        tail[9] = 0U;
      }
      const std::size_t prefix_bytes = stream.size();
      stream.insert(stream.end(), tail.begin(), tail.end());

      frame_decoder dec;
      std::vector<envelope> decoded;
      bool tail_rejected = false;
      std::size_t offset = 0;
      while (offset < prefix_bytes) {
        const std::size_t remaining = prefix_bytes - offset;
        const std::size_t step =
            std::min(remaining, 1U + static_cast<std::size_t>(rng() % 11U));
        const auto res = dec.feed(stream.data() + offset, step);
        offset += step;
        ASSERT_TRUE(res.has_value()) << res.error().to_string();
        CheckDecoded(res.value());
        decoded.insert(decoded.end(), res.value().begin(), res.value().end());
      }
      EXPECT_EQ(decoded.size(), prefix_count);
      while (offset < stream.size()) {
        const std::size_t remaining = stream.size() - offset;
        const std::size_t step =
            std::min(remaining, 1U + static_cast<std::size_t>(rng() % 11U));
        const auto res = dec.feed(stream.data() + offset, step);
        offset += step;
        if (!res.has_value()) {
          record_error(cov, res.error().code);
          tail_rejected = true;
          break;
        }
        CheckDecoded(res.value());
      }
      EXPECT_TRUE(tail_rejected);
      ++cov.multi_frame_corrupt_tail_hits;
    }
  }

  // 4) Prove coverage via the coverage table.
  for (std::size_t len = 0; len < cov.length_hits.size(); ++len) {
    EXPECT_GE(cov.length_hits[len], 2U) << "uncovered length " << len;
  }
  for (std::size_t pos = 0; pos < cov.header_byte_hits.size(); ++pos) {
    EXPECT_GE(cov.header_byte_hits[pos], kXorPatterns.size())
        << "uncovered header byte " << pos;
  }
  EXPECT_GT(cov.bad_magic_hits, 0U);
  EXPECT_GT(cov.unsupported_version_hits, 0U);
  EXPECT_GT(cov.frame_too_large_hits, 0U);
  EXPECT_GT(cov.bad_envelope_hits, 0U);
  EXPECT_EQ(cov.multi_frame_corrupt_tail_hits, 16U);
}

}  // namespace
