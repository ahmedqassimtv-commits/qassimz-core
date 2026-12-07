// Protocol URL parser, doc-type grammar, and session open policy tests
// (ORDER 54, Stage 1, PR 4 — rules 38 to 42, 44).
#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <string>
#include <string_view>

#include "association_win32.hpp"
#include "command_line.hpp"
#include "protocol_url.hpp"
#include "qcore/host/activation.hpp"

namespace {

using qassimz::host_app::format_association_command_utf8;
using qassimz::host_app::is_valid_protocol_doc_type;
using qassimz::host_app::kMaxProtocolDocTypeChars;
using qassimz::host_app::kMaxProtocolUrlChars;
using qassimz::host_app::launch_request;
using qassimz::host_app::parse_launch_args;
using qassimz::host_app::parse_protocol_url;
using qassimz::host_app::protocol_open_policy;

TEST(ProtocolUrl, ValidUrlWithTypeAndArabicPathRoundTrips) {
  // UTF-8 percent-encoded "C:\مستندات\تقرير.qdt":
  // م=D9%85 س=D8%B3 ت=D8%AA ن=D9%86 د=D8%AF ا=D8%A7 ت=D8%AA
  // ت=D8%AA ق=D9%82 ر=D8%B1 ي=D9%8A ر=D8%B1
  const std::string url =
      "qassimz://open?type=qassimz.hub.workspace&path="
      "C%3A%5C%D9%85%D8%B3%D8%AA%D9%86%D8%AF%D8%A7%D8%AA%5C"
      "%D8%AA%D9%82%D8%B1%D9%8A%D8%B1.qdt";
  const auto parsed = parse_protocol_url(url);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  EXPECT_EQ(parsed.value().action, "open");
  EXPECT_EQ(parsed.value().doc_type, "qassimz.hub.workspace");
  EXPECT_EQ(parsed.value().path,
            "C:\\\xD9\x85\xD8\xB3\xD8\xAA\xD9\x86\xD8\xAF\xD8\xA7\xD8\xAA\\"
            "\xD8\xAA\xD9\x82\xD8\xB1\xD9\x8A\xD8\xB1.qdt");
}

TEST(ProtocolUrl, RejectsLengthOverCap) {
  const std::string prefix = "qassimz://open?path=C:/";
  const std::string exact(kMaxProtocolUrlChars - prefix.size(), 'a');
  const auto ok_res = parse_protocol_url(prefix + exact);
  ASSERT_TRUE(ok_res.has_value()) << ok_res.error().to_string();
  EXPECT_EQ((prefix + exact).size(), kMaxProtocolUrlChars);

  const std::string over = prefix + exact + "b";
  EXPECT_GT(over.size(), kMaxProtocolUrlChars);
  const auto err_res = parse_protocol_url(over);
  ASSERT_FALSE(err_res.has_value());
  EXPECT_EQ(err_res.error().code, qcore::host::kActivationBadRecord);
}

TEST(ProtocolUrl, RejectsUnknownSchemeAndAction) {
  EXPECT_FALSE(parse_protocol_url("https://open?path=C:/a.qdt").has_value());
  EXPECT_FALSE(parse_protocol_url("qassimz://delete?path=C:/a.qdt").has_value());
  EXPECT_FALSE(parse_protocol_url("qassimz://exec?path=C:/a.qdt").has_value());
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=C:/a.qdt#frag").has_value());
}

TEST(ProtocolUrl, RejectsDuplicateOrUnknownParameters) {
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=C:/a.qdt&path=C:/b.qdt")
          .has_value());
  EXPECT_FALSE(
      parse_protocol_url(
          "qassimz://open?type=qassimz.hub.workspace&type=qassimz.hub.doc&path=C:/a.qdt")
          .has_value());
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=C:/a.qdt&cmd=calc.exe")
          .has_value());
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=C:/a.qdt&script=alert(1)")
          .has_value());
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=C:/a.qdt&url=https://evil.test")
          .has_value());
}

TEST(ProtocolUrl, RejectsMissingOrRelativePath) {
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?type=qassimz.hub.workspace")
          .has_value());
  EXPECT_FALSE(parse_protocol_url("qassimz://open?path=").has_value());
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=relative%2Fdoc.qdt").has_value());
}

TEST(ProtocolUrl, RejectsDeviceUncAndControlCharPaths) {
  // Device path: \\.\pipe\test
  const auto dev =
      parse_protocol_url("qassimz://open?path=%5C%5C.%5Cpipe%5Ctest");
  ASSERT_FALSE(dev.has_value());
  EXPECT_EQ(dev.error().code, qcore::host::kActivationBadPath);

  // UNC path: \\server\share\doc.qdt
  const auto unc =
      parse_protocol_url("qassimz://open?path=%5C%5Cserver%5Cshare%5Cdoc.qdt");
  ASSERT_FALSE(unc.has_value());
  EXPECT_EQ(unc.error().code, qcore::host::kActivationBadPath);

  // Control characters (%00 and %0A) and invalid UTF-8 (%FF%FE)
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=C%3A%5Cdoc%00.qdt").has_value());
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=C%3A%5Cdoc%0A.qdt").has_value());
  EXPECT_FALSE(
      parse_protocol_url("qassimz://open?path=C%3A%5C%FF%FE.qdt").has_value());
}

TEST(ProtocolUrl, RejectsUtf8SurrogateAfterDecoding) {
  const auto res =
      parse_protocol_url("qassimz://open?path=C%3A%5C%ED%A0%80.qdt");
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::host::kActivationBadPath);
}

TEST(ProtocolUrl, RejectsTwoByteOverlongUtf8AfterDecoding) {
  const auto res =
      parse_protocol_url("qassimz://open?path=C%3A%5C%C0%AF.qdt");
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::host::kActivationBadPath);
}

TEST(ProtocolUrl, RejectsFourByteOverlongUtf8AfterDecoding) {
  const auto res =
      parse_protocol_url("qassimz://open?path=C%3A%5C%F0%82%82%AC.qdt");
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::host::kActivationBadPath);
}

TEST(ProtocolUrl, DocTypeGrammarBounds) {
  EXPECT_FALSE(is_valid_protocol_doc_type(""));
  EXPECT_FALSE(is_valid_protocol_doc_type("a.b"));                // 2 segments
  EXPECT_TRUE(is_valid_protocol_doc_type("a.b.c"));                // 3 segments
  EXPECT_TRUE(is_valid_protocol_doc_type("qassimz.hub.workspace"));
  EXPECT_TRUE(is_valid_protocol_doc_type("a.b.c.d.e.f"));          // 6 segments
  EXPECT_FALSE(is_valid_protocol_doc_type("a.b.c.d.e.f.g"));       // 7 segments
  EXPECT_FALSE(is_valid_protocol_doc_type("Qassimz.hub.workspace"));
  EXPECT_FALSE(is_valid_protocol_doc_type("qassimz..workspace"));

  // Exact 96-char boundary (3 segments: 31 + 1 + 31 + 1 + 32 = 96)
  const std::string max_ok =
      std::string(31, 'a') + "." + std::string(31, 'b') + "." +
      std::string(32, 'c');
  ASSERT_EQ(max_ok.size(), kMaxProtocolDocTypeChars);
  EXPECT_TRUE(is_valid_protocol_doc_type(max_ok));
  EXPECT_FALSE(is_valid_protocol_doc_type(max_ok + "d"));
}

TEST(ProtocolUrl, OpenPolicyKnownRootAndSessionMemory) {
  const std::filesystem::path known_root = std::filesystem::path("C:/QassimzDocs/");
  protocol_open_policy policy({known_root});

  EXPECT_TRUE(policy.is_in_known_root(std::filesystem::path("C:/QassimzDocs")));
  EXPECT_TRUE(policy.is_in_known_root(known_root / "sub" / "file.qdt"));
  EXPECT_FALSE(policy.is_in_known_root(std::filesystem::path("C:/Other/file.qdt")));

  const std::string external = "C:/Other/file.qdt";
  EXPECT_FALSE(policy.remembered(external).has_value());
  policy.remember(external, protocol_open_policy::decision::deny);
  ASSERT_TRUE(policy.remembered(external).has_value());
  EXPECT_EQ(policy.remembered(external)
                .value_or(protocol_open_policy::decision::allow),
            protocol_open_policy::decision::deny);
}

TEST(ProtocolUrl, ParseLaunchArgsDistinguishesProtocolAndShell) {
  const std::array<std::string_view, 1> proto_args = {
      "qassimz://open?type=qassimz.hub.workspace&path=C%3A%5CDocs%5Ca.qdt"};
  const auto proto = parse_launch_args(proto_args);
  ASSERT_TRUE(proto.has_value()) << proto.error().to_string();
  ASSERT_TRUE(proto.value().has_value());
  const launch_request proto_req = proto.value().value_or(launch_request{});
  EXPECT_EQ(proto_req.origin, "protocol");
  EXPECT_EQ(proto_req.doc_type, "qassimz.hub.workspace");
  EXPECT_EQ(proto_req.path, "C:\\Docs\\a.qdt");

  const std::array<std::string_view, 1> shell_args = {"C:\\Docs\\a.qdt"};
  const auto shell = parse_launch_args(shell_args);
  ASSERT_TRUE(shell.has_value()) << shell.error().to_string();
  ASSERT_TRUE(shell.value().has_value());
  const launch_request shell_req = shell.value().value_or(launch_request{});
  EXPECT_EQ(shell_req.origin, "shell");
  EXPECT_TRUE(shell_req.doc_type.empty());
  EXPECT_EQ(shell_req.path, "C:\\Docs\\a.qdt");
}

TEST(ProtocolUrl, FormatAssociationCommandQuotesSpacesAndArabic) {
  const std::string with_space =
      format_association_command_utf8("C:\\Program Files\\Qassimz\\qassimz-host.exe");
  EXPECT_EQ(with_space,
            "\"C:\\Program Files\\Qassimz\\qassimz-host.exe\" \"%1\"");

  const std::string arabic_exe =
      "C:\\Users\\\xD9\x82\xD8\xA7\xD8\xB3\xD9\x85\\qassimz-host.exe";
  EXPECT_EQ(format_association_command_utf8(arabic_exe),
            "\"" + arabic_exe + "\" \"%1\"");
}

}  // namespace
