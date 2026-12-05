// qcore::security IPC identity & constant-time comparison tests
// (Phase 05 PR 1, Instinct amendment 6).
//
// Portable tests exercise constant_time_equal and every branch of
// decide_pipe_client via synthetic pipe_client_identity inputs (wrong SID,
// unreadable token, PID mismatch, zero expected PID, valid). Windows
// integration tests verify inspect_pipe_client on a real Named Pipe and
// invalid handles.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/error.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/ipc_identity.hpp"
#include "qcore/security/process_hardening.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <thread>
#endif

namespace {

using qcore::security::constant_time_equal;
using qcore::security::decide_pipe_client;
using qcore::security::inspect_pipe_client;
using qcore::security::pipe_client_identity;
using qcore::security::unique_file_handle;

TEST(SecurityCryptoTest, ConstantTimeEqualMatchesAndRejects) {
  const std::array<std::uint8_t, 4> a{0x01, 0x23, 0x45, 0x67};
  const std::array<std::uint8_t, 4> b{0x01, 0x23, 0x45, 0x67};
  const std::array<std::uint8_t, 4> diff_first{0x00, 0x23, 0x45, 0x67};
  const std::array<std::uint8_t, 4> diff_last{0x01, 0x23, 0x45, 0x66};
  const std::array<std::uint8_t, 3> shorter{0x01, 0x23, 0x45};
  const std::vector<std::uint8_t> empty_a;
  const std::vector<std::uint8_t> empty_b;

  EXPECT_TRUE(constant_time_equal(a, b));
  EXPECT_TRUE(constant_time_equal(empty_a, empty_b));
  EXPECT_FALSE(constant_time_equal(a, diff_first));
  EXPECT_FALSE(constant_time_equal(a, diff_last));
  EXPECT_FALSE(constant_time_equal(a, shorter));
  EXPECT_FALSE(constant_time_equal(a, empty_a));
}

TEST(SecurityIpcIdentityTest, DecidePipeClientAcceptsValidIdentity) {
  const pipe_client_identity valid{4242U, true, true};
  const qcore::result<void> res = decide_pipe_client(valid, 4242U);
  EXPECT_TRUE(res.has_value());
}

TEST(SecurityIpcIdentityTest,
     DecidePipeClientEnforcesTokenAndSidWhenExpectedPidIsZero) {
  // D-11: expected_pid == 0 is a configuration failure, not a
  // skip — it used to accept any peer. Every identity is denied
  // with the PID-mismatch code, including an otherwise valid one.
  const pipe_client_identity valid{4242U, true, true};
  const qcore::result<void> valid_res = decide_pipe_client(valid, 0U);
  ASSERT_FALSE(valid_res.has_value());
  EXPECT_EQ(valid_res.error().code,
            qcore::security::errors::kSecurityPeerPidMismatch);

  const pipe_client_identity unreadable{4242U, false, true};
  const qcore::result<void> unreadable_res = decide_pipe_client(unreadable, 0U);
  ASSERT_FALSE(unreadable_res.has_value());
  EXPECT_EQ(unreadable_res.error().code,
            qcore::security::errors::kSecurityPeerPidMismatch);

  const pipe_client_identity wrong_sid{4242U, true, false};
  const qcore::result<void> wrong_sid_res = decide_pipe_client(wrong_sid, 0U);
  ASSERT_FALSE(wrong_sid_res.has_value());
  EXPECT_EQ(wrong_sid_res.error().code,
            qcore::security::errors::kSecurityPeerPidMismatch);
}

TEST(SecurityIpcIdentityTest, DecidePipeClientRejectsPidMismatchAndZeroPid) {
  const pipe_client_identity wrong_pid{9999U, true, true};
  const qcore::result<void> wrong_res = decide_pipe_client(wrong_pid, 4242U);
  ASSERT_FALSE(wrong_res.has_value());
  EXPECT_EQ(wrong_res.error().code,
            qcore::security::errors::kSecurityPeerPidMismatch);

  const pipe_client_identity zero_pid{0U, true, true};
  const qcore::result<void> zero_res = decide_pipe_client(zero_pid, 4242U);
  ASSERT_FALSE(zero_res.has_value());
  EXPECT_EQ(zero_res.error().code,
            qcore::security::errors::kSecurityPeerPidMismatch);
}

TEST(SecurityIpcIdentityTest, DecidePipeClientRejectsUnreadableToken) {
  const pipe_client_identity unreadable{4242U, false, false};
  const qcore::result<void> res = decide_pipe_client(unreadable, 4242U);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code,
            qcore::security::errors::kSecurityPeerTokenUnreadable);
}

TEST(SecurityIpcIdentityTest, DecidePipeClientRejectsWrongSid) {
  // Synthetic wrong-SID case (Instinct amendment 6: CI runners have no second
  // Windows user account, so the pure decision seam proves wrong-SID rejection).
  const pipe_client_identity wrong_sid{4242U, true, false};
  const qcore::result<void> res = decide_pipe_client(wrong_sid, 4242U);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code,
            qcore::security::errors::kSecurityPeerSidMismatch);
}

TEST(SecurityIpcIdentityTest, DecidePipeClientEnforcesCheckPriority) {
  // PID mismatch takes precedence over unreadable token / wrong SID.
  const pipe_client_identity all_bad{100U, false, false};
  const qcore::result<void> pid_first = decide_pipe_client(all_bad, 200U);
  ASSERT_FALSE(pid_first.has_value());
  EXPECT_EQ(pid_first.error().code,
            qcore::security::errors::kSecurityPeerPidMismatch);

  // Unreadable token takes precedence over wrong SID even if sid flag is true.
  const pipe_client_identity unreadable_flag{200U, false, true};
  const qcore::result<void> token_first =
      decide_pipe_client(unreadable_flag, 200U);
  ASSERT_FALSE(token_first.has_value());
  EXPECT_EQ(token_first.error().code,
            qcore::security::errors::kSecurityPeerTokenUnreadable);
}

// SEC-07 (defect sweep Commit 5c): unreadable-token failures are no
// longer flattened — each reason produces its own message (with the
// Win32 code) while the error code stays kSecurityPeerTokenUnreadable
// and every case still fails closed.
TEST(SecurityIpcIdentityTest, IpcIdentityErrorGranularity) {
  using qcore::security::token_unreadable_reason;
  struct Case {
    token_unreadable_reason reason;
    const char* needle;
  };
  const Case cases[] = {
      {token_unreadable_reason::impersonation_failed, "impersonation failed"},
      {token_unreadable_reason::token_open_failed, "could not be opened"},
      {token_unreadable_reason::sid_read_failed, "SID could not be read"},
      {token_unreadable_reason::pid_changed, "PID changed"},
  };
  std::vector<std::string> messages;
  for (const Case& c : cases) {
    pipe_client_identity identity{4242U, false, false};
    identity.unreadable_reason = c.reason;
    identity.token_win32_error = 5U;
    const auto res = decide_pipe_client(identity, 4242U);
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code,
              qcore::security::errors::kSecurityPeerTokenUnreadable);
    EXPECT_NE(res.error().message.find(c.needle), std::string::npos)
        << res.error().message;
    EXPECT_NE(res.error().message.find("win32=5"), std::string::npos);
    messages.push_back(res.error().message);
  }
  // All four messages are distinct.
  for (std::size_t i = 0; i < messages.size(); ++i) {
    for (std::size_t j = i + 1; j < messages.size(); ++j) {
      EXPECT_NE(messages[i], messages[j]);
    }
  }
}

#ifdef _WIN32

TEST(SecurityIpcIdentityTest, InspectPipeClientRejectsNullAndInvalidHandle) {
  const auto null_res = inspect_pipe_client(nullptr);
  ASSERT_FALSE(null_res.has_value());
  EXPECT_EQ(null_res.error().code, qcore::errors::kInvalidArgument);

  const auto invalid_res = inspect_pipe_client(INVALID_HANDLE_VALUE);
  ASSERT_FALSE(invalid_res.has_value());
  EXPECT_EQ(invalid_res.error().code, qcore::errors::kInvalidArgument);
}

TEST(SecurityIpcIdentityTest, InspectPipeClientVerifiesConnectedSameUserPipe) {
  const std::uint32_t self_pid =
      static_cast<std::uint32_t>(::GetCurrentProcessId());
  const std::wstring pipe_name =
      L"\\\\.\\pipe\\qassimz-sec-id-test-" + std::to_wstring(self_pid);

  HANDLE raw_server = ::CreateNamedPipeW(
      pipe_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
          PIPE_REJECT_REMOTE_CLIENTS,
      1, 4096, 4096, 0, nullptr);
  ASSERT_NE(raw_server, INVALID_HANDLE_VALUE);
  unique_file_handle server_pipe(raw_server);

  unique_file_handle client_pipe;
  std::thread connector([&pipe_name, &client_pipe] {
    HANDLE raw_client = ::CreateFileW(
        pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING,
        SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    client_pipe.reset(raw_client);
  });

  const BOOL connected =
      ::ConnectNamedPipe(server_pipe.native_handle(), nullptr);
  const DWORD connect_err = connected == FALSE ? ::GetLastError() : 0;
  connector.join();
  ASSERT_TRUE(connected != FALSE || connect_err == ERROR_PIPE_CONNECTED);
  ASSERT_TRUE(static_cast<bool>(client_pipe));

  const auto inspected = inspect_pipe_client(server_pipe.native_handle());
  ASSERT_TRUE(inspected.has_value()) << inspected.error().to_string();
  const pipe_client_identity& id = inspected.value();
  EXPECT_EQ(id.pid, self_pid);
  EXPECT_TRUE(id.token_readable);
  EXPECT_TRUE(id.sid_matches_current_user);

  EXPECT_TRUE(decide_pipe_client(id, self_pid).has_value());
  const auto mismatch = decide_pipe_client(id, self_pid + 1U);
  ASSERT_FALSE(mismatch.has_value());
  EXPECT_EQ(mismatch.error().code,
            qcore::security::errors::kSecurityPeerPidMismatch);

  static_cast<void>(::DisconnectNamedPipe(server_pipe.native_handle()));
}

#endif  // _WIN32

}  // namespace
