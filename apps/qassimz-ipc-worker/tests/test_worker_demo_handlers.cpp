// APP-01 (defect sweep Commit 10): under QASSIMZ_TESTING the demo
// handlers register and answer; the production TU
// (test_worker_prod_handlers.cpp, compiled without the define)
// proves the same registration is empty there.
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "demo_handlers.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"

namespace {

qcore::ipc::envelope make_request(const char* type,
                                  std::vector<std::uint8_t> payload) {
  qcore::ipc::envelope request;
  request.kind = qcore::ipc::message_kind::request;
  request.correlation_id = 42;
  request.type = type;
  request.payload = std::move(payload);
  return request;
}

}  // namespace

TEST(WorkerDemoHandlers, TestingBuildRegistersDemoHandlers) {
  qcore::ipc::router router;
  bool shutdown_requested = false;
  const auto registered =
      qassimz::worker::register_demo_handlers(router, shutdown_requested);
  ASSERT_TRUE(registered.has_value()) << registered.error().to_string();
  EXPECT_TRUE(router.has_handler("demo.echo"));
  EXPECT_TRUE(router.has_handler("demo.delay"));
  EXPECT_TRUE(router.has_handler("demo.shutdown"));

  const auto echo = router.dispatch(make_request("demo.echo", {1, 2, 3}));
  ASSERT_TRUE(echo.has_value());
  EXPECT_EQ(echo.value().payload, (std::vector<std::uint8_t>{1, 2, 3}));

  const auto shutdown = router.dispatch(make_request("demo.shutdown", {}));
  ASSERT_TRUE(shutdown.has_value());
  EXPECT_TRUE(shutdown_requested);
  EXPECT_EQ(shutdown.value().payload,
            (std::vector<std::uint8_t>{'b', 'y', 'e'}));
}
