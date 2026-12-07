// Unit and Win32 two-process tests for ORDER 54 Stage 1B single-instance
// handoff.
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "command_line.hpp"
#include "host_paths.hpp"
#include "qcore/error.hpp"
#include "qcore/host/activation.hpp"
#include "qcore/path_text.hpp"
#include "qcore/storage/instance_lock.hpp"
#include "single_instance_handoff.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

using qassimz::host_app::already_running_outcome;
using qassimz::host_app::handle_already_running;

constexpr int kStartupFailureCode = 1;

TEST(SingleInstanceHandoff, NoPathShowsAlreadyRunningMessageWithoutDelivering) {
  bool deliver_called = false;
  const already_running_outcome outcome = handle_already_running(
      std::filesystem::path("C:\\unused"), std::nullopt, kStartupFailureCode,
      std::chrono::milliseconds{100},
      [&deliver_called](const std::filesystem::path&,
                        const qcore::host::activation_request&,
                        std::chrono::milliseconds) {
        deliver_called = true;
        return qcore::result<void>::ok();
      });
  EXPECT_FALSE(deliver_called);
  EXPECT_EQ(outcome.exit_code, kStartupFailureCode);
  EXPECT_TRUE(outcome.show_message);
  EXPECT_EQ(outcome.message, "QASSIMZ Host is already running.");
}

TEST(SingleInstanceHandoff, WithPathDeliversRequestAndExitsZeroSilently) {
  std::filesystem::path seen_root;
  qcore::host::activation_request seen_request;
  std::chrono::milliseconds seen_wait{0};

  const std::filesystem::path root("C:\\data\\QASSIMZ.Host");
  const already_running_outcome outcome = handle_already_running(
      root, std::string("C:\\docs\\project.qdt"), kStartupFailureCode,
      std::chrono::milliseconds{2000},
      [&](const std::filesystem::path& r,
          const qcore::host::activation_request& req,
          std::chrono::milliseconds w) {
        seen_root = r;
        seen_request = req;
        seen_wait = w;
        return qcore::result<void>::ok();
      });

  EXPECT_EQ(outcome.exit_code, 0);
  EXPECT_FALSE(outcome.show_message);
  EXPECT_TRUE(outcome.message.empty());
  EXPECT_EQ(seen_root, root);
  EXPECT_EQ(seen_request.schema_version, qcore::host::kActivationSchemaVersion);
  EXPECT_EQ(seen_request.action, "open");
  EXPECT_EQ(seen_request.path, "C:\\docs\\project.qdt");
  EXPECT_EQ(seen_request.origin, "shell");
  EXPECT_EQ(seen_wait, std::chrono::milliseconds{2000});
}

TEST(SingleInstanceHandoff, DeliveryFailureShowsAlreadyRunningPlusReason) {
  const already_running_outcome outcome = handle_already_running(
      std::filesystem::path("C:\\data\\QASSIMZ.Host"),
      std::string("C:\\docs\\project.qdt"), kStartupFailureCode,
      std::chrono::milliseconds{200},
      [](const std::filesystem::path&, const qcore::host::activation_request&,
         std::chrono::milliseconds) {
        return qcore::result<void>::err(qcore::make_error(
            qcore::host::kActivationDeliveryTimeout,
            "running instance did not consume record within timeout",
            "qcore.host.activation"));
      });

  EXPECT_EQ(outcome.exit_code, kStartupFailureCode);
  EXPECT_TRUE(outcome.show_message);
  EXPECT_NE(outcome.message.find("QASSIMZ Host is already running."),
            std::string::npos);
  EXPECT_NE(outcome.message.find("did not consume record"), std::string::npos);
  EXPECT_NE(outcome.message.find(
                std::to_string(qcore::host::kActivationDeliveryTimeout)),
            std::string::npos);
}

#ifdef _WIN32
TEST(SingleInstanceHandoffWin32, TwoProcessHandoffEndToEnd) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / "qcore-handoff-e2e";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  ASSERT_TRUE(std::filesystem::create_directories(root, ec));

  // Running host holds the real single-instance lock.
  auto lock_res = qcore::storage::instance_lock::acquire(
      qassimz::host_app::instance_lock_file(root));
  ASSERT_TRUE(lock_res.has_value()) << lock_res.error().to_string();
  auto held_lock = std::move(lock_res).take_value();
  ASSERT_TRUE(held_lock.held());

  // Create a real document file to hand over and open read-only.
  const std::filesystem::path doc_path = root / "my sample.qdt";
  const std::string expected_payload = "order54-stage1-pr2-handoff";
  {
    std::ofstream out(doc_path, std::ios::binary);
    ASSERT_TRUE(out.is_open());
    out << expected_payload;
  }

  // Launch the second-process probe with --open "<doc_path>" and the test
  // root in QCORE_HANDOFF_PROBE_ROOT.
  ASSERT_NE(::SetEnvironmentVariableW(L"QCORE_HANDOFF_PROBE_ROOT",
                                      root.c_str()),
            FALSE);
  std::wstring cmd = std::wstring(L"\"") +
                     qcore::path_from_utf8(QCORE_HANDOFF_PROBE_PATH).wstring() +
                     L"\" --open \"" + doc_path.wstring() + L"\"";
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION proc{};
  const BOOL created = ::CreateProcessW(
      nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
      &startup, &proc);
  ::SetEnvironmentVariableW(L"QCORE_HANDOFF_PROBE_ROOT", nullptr);
  ASSERT_EQ(created, TRUE);
  qcore::security::unique_file_handle process_handle(proc.hProcess);
  qcore::security::unique_file_handle thread_handle(proc.hThread);

  // Running host polls take_record() until the activation record arrives.
  std::optional<qcore::host::activation_request> received;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (std::chrono::steady_clock::now() < deadline && !received.has_value()) {
    auto taken = qcore::host::take_record(root);
    ASSERT_TRUE(taken.has_value()) << taken.error().to_string();
    if (taken.value().has_value()) {
      received = std::move(taken).take_value();
      break;
    }
    ::Sleep(15);
  }
  ASSERT_TRUE(received.has_value()) << "activation record never arrived";
  const qcore::host::activation_request req =
      received.value_or(qcore::host::activation_request{});
  EXPECT_EQ(req.path, qcore::path_to_utf8(doc_path));
  EXPECT_EQ(req.origin, "shell");

  // Open the received document read-only through the no-reparse helper and
  // verify its contents.
  const auto doc_handle = qassimz::host_app::open_document_readonly_no_reparse(
      qcore::path_from_utf8(req.path));
  ASSERT_TRUE(doc_handle.has_value()) << doc_handle.error().to_string();
  std::string buffer(expected_payload.size(), '\0');
  DWORD bytes_read = 0;
  ASSERT_NE(::ReadFile(static_cast<HANDLE>(doc_handle.value().native_handle()),
                       buffer.data(), static_cast<DWORD>(buffer.size()),
                       &bytes_read, nullptr),
            FALSE);
  EXPECT_EQ(bytes_read, static_cast<DWORD>(expected_payload.size()));
  EXPECT_EQ(buffer, expected_payload);

  // Second process must exit 0 silently now that the record was consumed.
  const DWORD waited = ::WaitForSingleObject(
      static_cast<HANDLE>(process_handle.native_handle()), 10000);
  ASSERT_EQ(waited, WAIT_OBJECT_0);
  DWORD exit_code = 99;
  ASSERT_NE(::GetExitCodeProcess(
                static_cast<HANDLE>(process_handle.native_handle()),
                &exit_code),
            FALSE);
  EXPECT_EQ(exit_code, 0U);

  // Record directory must have no leftover qact-*.qrec files, and the host's
  // instance lock must still be held.
  for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
    const std::string name = qcore::path_to_utf8(entry.path().filename());
    EXPECT_FALSE(qcore::host::is_activation_record_file_name(name)) << name;
  }
  EXPECT_TRUE(held_lock.held());

  held_lock.release();
  std::filesystem::remove_all(root, ec);
}
#endif

}  // namespace
