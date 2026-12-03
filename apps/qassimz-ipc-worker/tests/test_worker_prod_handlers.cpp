// APP-01 (defect sweep Commit 10): this TU is compiled WITHOUT
// QASSIMZ_TESTING (see the worker CMakeLists) — the production
// gating itself is under test: demo.* handlers must be absent and
// answer unknown_type.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "demo_handlers.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"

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
