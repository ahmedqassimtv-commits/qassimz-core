// Portable tests for host.open_document payload validator (ORDER 57,
// section 6.2).
#include <gtest/gtest.h>

#include <string>

#include "document_open.hpp"
#include "qcore/json/json.hpp"

namespace {

using qassimz::host_app::make_worker_failed_reply;
using qassimz::host_app::validate_open_document_request;
using qcore::json::value;

}  // namespace

TEST(HostDocumentOpen, AcceptsValidPathObject) {
  const value payload = value::object({{"path", value::string("/x")}});
  EXPECT_TRUE(validate_open_document_request(payload));
}

TEST(HostDocumentOpen, RejectsInvalidPayloads) {
  // Missing path
  EXPECT_FALSE(validate_open_document_request(value::object({})));
  // Empty path string
  EXPECT_FALSE(validate_open_document_request(
      value::object({{"path", value::string("")}})));
  // Non-string path
  EXPECT_FALSE(validate_open_document_request(
      value::object({{"path", value::integer(42)}})));
  EXPECT_FALSE(validate_open_document_request(
      value::object({{"path", value::boolean(true)}})));
  // Extra key
  EXPECT_FALSE(validate_open_document_request(
      value::object({{"path", value::string("/x")},
                     {"extra", value::string("y")}})));
  // Non-object payload
  EXPECT_FALSE(validate_open_document_request(value::string("/x")));
  EXPECT_FALSE(validate_open_document_request(value::boolean(false)));
  EXPECT_FALSE(validate_open_document_request(value{}));
}

TEST(HostDocumentOpen, WorkerFailedReplyFormat) {
  const value reply = make_worker_failed_reply(1011);
  ASSERT_TRUE(reply.is_object());
  const value* ok = reply.find("ok");
  const value* code = reply.find("code");
  const value* message = reply.find("message");
  ASSERT_NE(ok, nullptr);
  ASSERT_NE(code, nullptr);
  ASSERT_NE(message, nullptr);
  if (ok == nullptr || code == nullptr || message == nullptr) {
    return;
  }
  EXPECT_FALSE(ok->as_boolean());
  EXPECT_EQ(code->as_string(), "worker_failed");
  EXPECT_EQ(message->as_string(), "1011");
}
