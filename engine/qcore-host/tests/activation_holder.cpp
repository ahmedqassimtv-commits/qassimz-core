// Two-process handoff holder for the activation tests (ORDER 54,
// Stage 1, PR 1), following the qcore-storage-lock-holder pattern.
//
// Usage: qcore-host-activation-holder <activation-root> <output-file>
//
// Polls the activation root with take_record() until one record is
// consumed, writes the received path (UTF-8) to the output file through
// write_file_atomic, and exits 0. Exits 3 when a record fails
// validation and 2 when nothing arrives within the bounded wait, so
// the test can fail fast on observable state instead of sleeping.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "qcore/host/activation.hpp"
#include "qcore/path_text.hpp"
#include "qcore/storage/atomic_file.hpp"

int wmain(int argc, wchar_t* argv[]) {
  if (argc == 4 && std::wstring(argv[1]) == L"--deliver") {
    const std::filesystem::path root{argv[2]};
    const std::filesystem::path doc_path{argv[3]};
    qcore::host::activation_request req;
    req.action = "open";
    req.path = qcore::path_to_utf8(doc_path);
    req.doc_type = "com.qassimz.document";
    req.origin = "shell";
    const auto delivered = qcore::host::deliver_activation(
        root, req, std::chrono::milliseconds{10000});
    return delivered.has_value() ? 0 : 5;
  }
  if (argc != 3) {
    return 64;
  }
  const std::filesystem::path root{argv[1]};
  const std::filesystem::path output{argv[2]};
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds{15};
  while (std::chrono::steady_clock::now() < deadline) {
    auto taken = qcore::host::take_record(root);
    if (!taken.has_value()) {
      return 3;
    }
    if (taken.value().has_value()) {
      const std::string& path = taken.value()->path;
      const std::vector<std::uint8_t> bytes(path.begin(), path.end());
      const auto written = qcore::storage::write_file_atomic(output, bytes);
      return written.has_value() ? 0 : 4;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{25});
  }
  return 2;
}
