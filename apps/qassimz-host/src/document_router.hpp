// apps/qassimz-host — document_router interface and Stage 1 routing stub
// (ORDER 54, Stage 1, PR 4 — rules 36, 37, 44).
//
// Defines the interface a future Hub will implement without a behaviour
// change, plus the Stage 1 routing stub that opens a manifest file, reads
// at most `qdt_version` and `doc_type`, and routes or refuses with a clear
// named message. The stub MUST NOT grow into a .Qdt container reader;
// Stage 2 replaces its internals behind this interface.
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

#include "qcore/result.hpp"

namespace qassimz::host_app {

inline constexpr std::size_t kMaxStage1ManifestBytes = 65536;

struct route_decision {
  int qdt_version = 0;
  std::string doc_type;
  std::string target_app;

  friend bool operator==(const route_decision&,
                         const route_decision&) = default;
};

class document_router {
 public:
  document_router() = default;
  virtual ~document_router() = default;
  document_router(const document_router&) = delete;
  document_router& operator=(const document_router&) = delete;
  document_router(document_router&&) = delete;
  document_router& operator=(document_router&&) = delete;
  [[nodiscard]] virtual qcore::result<route_decision> route_document(
      const std::filesystem::path& manifest_path) const = 0;
};

// Stage 1 routing stub: reads at most qdt_version and doc_type from a flat
// JSON manifest file (refusing missing/unreadable files, JSON arrays,
// unsupported versions, or unknown doc_type with a named error).
class stage1_document_router final : public document_router {
 public:
  [[nodiscard]] qcore::result<route_decision> route_document(
      const std::filesystem::path& manifest_path) const override;
};

}  // namespace qassimz::host_app
