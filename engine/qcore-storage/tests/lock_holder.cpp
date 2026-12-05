// lock_holder — helper process for the two-process rollback-lock
// test (Phase 06 Step 4, item 4.5b). Acquires the rollback store
// file lock for the store path at argv[1] through the same detail
// seam production uses, writes "locked" to the ready file at
// argv[2], then holds the lock until stdin reaches EOF (the
// parent test closes the pipe) or a 60 s safety timeout passes.
// Exit 0 on clean release, 1 on any failure. A second thread or a
// second acquire in the same process cannot prove cross-process
// exclusion, so the test spawns this real second process.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "store_file_lock.hpp"

namespace {

int run_holder(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: lock_holder <store-path> <ready-file>\n");
    return 1;
  }
  auto lock = qcore::storage::detail::store_file_lock::acquire(
      std::filesystem::path(argv[1]));
  if (!lock.has_value()) {
    std::fprintf(stderr, "acquire failed: %s\n",
                 lock.error().to_string().c_str());
    return 1;
  }
  {
    std::ofstream ready(argv[2], std::ios::trunc);
    if (!ready) {
      std::fprintf(stderr, "ready file write failed\n");
      return 1;
    }
    ready << "locked\n";
  }
  // Hold until the parent closes our stdin (EOF) — bounded so a
  // dead parent cannot leak this process forever.
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds{60};
  while (std::chrono::steady_clock::now() < deadline) {
    const int ch = std::getchar();
    if (ch == EOF) {
      break;
    }
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run_holder(argc, argv);
  } catch (...) {
    // Nothing may escape main: a thrown exception here is a holder
    // failure, reported as exit 1 like every other failure path.
    return 1;
  }
}
