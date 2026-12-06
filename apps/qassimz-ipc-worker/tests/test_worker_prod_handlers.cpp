// APP-01 (defect sweep Commit 10): this TU is compiled WITHOUT
// QASSIMZ_TESTING (see the worker CMakeLists) — the production
// gating itself is under test: demo.* handlers must be absent and
// answer unknown_type.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "demo_handlers.hpp"
#include "registration.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"

// The production gating under test IS compile-time: without
// QASSIMZ_TESTING the analyzer can see every expectation below is
// a constant, which is exactly the property being pinned.
// C6326 (constant compared with constant) is therefore expected
// here and suppressed for this test only.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 6326)
#endif
TEST(WorkerDemoHandlers, ProductionBuildRejectsDemoHandlers) {
  qcore::ipc::router router;
  bool shutdown_requested = false;
  const auto registered =
      qassimz::worker::register_demo_handlers(router, shutdown_requested);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();
  EXPECT_FALSE(router.has_handler("demo.echo"));
  EXPECT_FALSE(router.has_handler("demo.delay"));
  EXPECT_FALSE(router.has_handler("demo.shutdown"));

  qcore::ipc::envelope request;
  request.kind = qcore::ipc::message_kind::request;
  request.correlation_id = 7;
  request.type = "demo.echo";
  request.payload = {1};
  const auto response = router.dispatch(request);
  ASSERT_TRUE(response.has_value());
  EXPECT_NE(response.value().flags & qcore::ipc::kFlagError, 0U);
  const std::string code(response.value().payload.begin(),
                         response.value().payload.end());
  EXPECT_EQ(code, "unknown_type");
  EXPECT_FALSE(shutdown_requested);
}

// D-04: the shipped registration entry point itself (linked from
// qassimz-ipc-worker-prod-objects, the same objects the
// production exe links) registers the production surface and no
// demo surface.
TEST(WorkerDemoHandlers, ProductionRegistrationHasNoDemoSurface) {
  qcore::ipc::router router;
  bool shutdown_requested = false;
  const auto registered =
      qassimz::worker::register_worker_handlers(router, shutdown_requested);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();
  EXPECT_TRUE(router.has_handler("worker.ping"));
  EXPECT_TRUE(router.has_handler("worker.shutdown"));
  EXPECT_FALSE(router.has_handler("demo.echo"));
  EXPECT_FALSE(router.has_handler("demo.delay"));
  EXPECT_FALSE(router.has_handler("demo.shutdown"));
  EXPECT_FALSE(shutdown_requested);
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif
