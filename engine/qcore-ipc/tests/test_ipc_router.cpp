// GTest suite for qcore::ipc router (Phase 04, Step 1). Pins the
// 3-argument register_handler pattern (validator runs before the
// handler), the dispatch error responses (unknown_type / bad_payload /
// handler_failed, echoing the correlation id), and the event fan-out.
#include "gtest/gtest.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/logging.hpp"

namespace {

using namespace qcore::ipc;

std::vector<std::uint8_t> BytesOf(const std::string& text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::string StringOf(const std::vector<std::uint8_t>& bytes) {
  return std::string(bytes.begin(), bytes.end());
}

envelope MakeRequest(std::uint64_t id, const std::string& type,
                     std::vector<std::uint8_t> payload = {}) {
  envelope request;
  request.kind = message_kind::request;
  request.flags = 0;
  request.correlation_id = id;
  request.type = type;
  request.payload = std::move(payload);
  return request;
}

envelope MakeEvent(const std::string& type,
                   std::vector<std::uint8_t> payload = {}) {
  envelope event;
  event.kind = message_kind::event;
  event.flags = 0;
  event.correlation_id = kReservedCorrelationId;
  event.type = type;
  event.payload = std::move(payload);
  return event;
}

// Dispatches `request` on `router`; the test fails if dispatch itself
// errors (dispatch returns ok() holding a response envelope, even for
// error responses).
envelope MustDispatch(router& router, const envelope& request) {
  auto response = router.dispatch(request);
  EXPECT_TRUE(response.has_value()) << response.error().to_string();
  if (!response.has_value()) {
    return envelope{};
  }
  return std::move(response).take_value();
}

TEST(RouterRegister, Ok) {
  router router;
  const auto registered = router.register_handler(
      "test.echo",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      });
  EXPECT_TRUE(registered.has_value());
  EXPECT_TRUE(router.has_handler("test.echo"));
}

TEST(RouterRegister, DuplicateIsRejected) {
  router router;
  const router::handler echo =
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      };
  ASSERT_TRUE(router.register_handler("test.echo", echo).has_value());
  const auto duplicate = router.register_handler("test.echo", echo);
  ASSERT_FALSE(duplicate.has_value());
  EXPECT_EQ(duplicate.error().code, qcore::errors::kInvalidArgument);
}

TEST(RouterRegister, EmptyTypeRejected) {
  router router;
  const auto registered = router.register_handler(
      "",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      });
  ASSERT_FALSE(registered.has_value());
  EXPECT_EQ(registered.error().code, qcore::errors::kInvalidArgument);
}

TEST(RouterRegister, LongTypeRejected) {
  router router;
  const auto registered = router.register_handler(
      std::string(129, 'a'),
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      });
  ASSERT_FALSE(registered.has_value());
  EXPECT_EQ(registered.error().code, qcore::errors::kInvalidArgument);
}

TEST(RouterRegister, EmptyHandlerRejected) {
  router router;
  const auto registered =
      router.register_handler("test.echo", router::handler{});
  ASSERT_FALSE(registered.has_value());
  EXPECT_EQ(registered.error().code, qcore::errors::kInvalidArgument);
}

TEST(RouterDispatch, HappyPathEchoesCorrelationId) {
  router router;
  ASSERT_TRUE(router.register_handler(
      "test.echo",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      }).has_value());
  const envelope response =
      MustDispatch(router, MakeRequest(77, "test.echo", BytesOf("hello")));
  EXPECT_EQ(response.kind, message_kind::response);
  EXPECT_EQ(response.flags, kFlagAck);
  EXPECT_EQ(response.correlation_id, 77U);
  EXPECT_EQ(response.type, "test.echo");
  EXPECT_EQ(StringOf(response.payload), "hello");
}

TEST(RouterDispatch, D34_LoggerFailureNeverEscapesDispatch) {
  // D-34: the two dispatch log sites that were unwrapped (unknown
  // type, handler failed) now go through a noexcept best-effort
  // guard. qcore::logging::logger is concrete and non-virtual, so
  // a throwing logger cannot be injected through the public API;
  // this test pins the observable contract — with a logger
  // attached, both paths return their error response instead of
  // propagating anything out of dispatch.
  qcore::logging::logger_options options;
  options.console_sink = false;
  options.debugger_sink = false;
  qcore::logging::logger log(options);
  router router(&log);
  ASSERT_TRUE(router.register_handler("demo.fail", [](const std::vector<std::uint8_t>&) {
                return qcore::result<std::vector<std::uint8_t>>::err(
                    qcore::make_error(qcore::errors::kIoError, "boom",
                                      "qcore.ipc.test"));
              }).has_value());

  const auto unknown = MustDispatch(router, MakeRequest(1, "demo.missing"));
  EXPECT_EQ(StringOf(unknown.payload), std::string(kCodeUnknownType));

  const auto failed = MustDispatch(router, MakeRequest(2, "demo.fail"));
  EXPECT_EQ(StringOf(failed.payload), std::string(kCodeHandlerFailed));
}

TEST(RouterDispatch, UnknownType) {
  router router;
  const envelope response = MustDispatch(router, MakeRequest(5, "nope"));
  EXPECT_EQ(response.kind, message_kind::response);
  EXPECT_EQ(response.flags, kFlagError);
  EXPECT_EQ(response.correlation_id, 5U);
  EXPECT_EQ(StringOf(response.payload), "unknown_type");
}

TEST(RouterDispatch, BadPayloadValidatorRunsFirst) {
  router router;
  int handler_calls = 0;
  ASSERT_TRUE(router.register_handler(
      "test.checked",
      [&handler_calls](const std::vector<std::uint8_t>& payload) {
        ++handler_calls;
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      },
      [](const std::vector<std::uint8_t>& payload) {
        return payload.size() == 4;
      }).has_value());
  const envelope response =
      MustDispatch(router, MakeRequest(1, "test.checked", {1, 2}));
  EXPECT_EQ(response.flags, kFlagError);
  EXPECT_EQ(StringOf(response.payload), "bad_payload");
  EXPECT_EQ(handler_calls, 0);
}

TEST(RouterDispatch, ValidatorPassLetsHandlerRun) {
  router router;
  ASSERT_TRUE(router.register_handler(
      "test.checked",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      },
      [](const std::vector<std::uint8_t>& payload) {
        return payload.size() == 4;
      }).has_value());
  const envelope response = MustDispatch(
      router, MakeRequest(1, "test.checked", {1, 2, 3, 4}));
  EXPECT_EQ(response.flags, kFlagAck);
  EXPECT_EQ(response.payload, std::vector<std::uint8_t>({1, 2, 3, 4}));
}

TEST(RouterDispatch, NoValidatorMeansNoCheck) {
  router router;
  ASSERT_TRUE(router.register_handler(
      "test.free",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      }).has_value());
  const envelope response =
      MustDispatch(router, MakeRequest(1, "test.free", {1}));
  EXPECT_EQ(response.flags, kFlagAck);
}

TEST(RouterDispatch, HandlerFailure) {
  router router;
  ASSERT_TRUE(router.register_handler(
      "test.fail",
      [](const std::vector<std::uint8_t>& payload) {
        (void)payload;
        return qcore::result<std::vector<std::uint8_t>>::err(
            qcore::make_error(qcore::errors::kInternal, "boom",
                              "qcore.ipc"));
      }).has_value());
  const envelope response = MustDispatch(router, MakeRequest(9, "test.fail"));
  EXPECT_EQ(response.flags, kFlagError);
  EXPECT_EQ(response.correlation_id, 9U);
  EXPECT_EQ(StringOf(response.payload), "handler_failed");
}

TEST(RouterDispatch, ThrowingHandlerBecomesHandlerFailed) {
  router router;
  ASSERT_TRUE(router.register_handler(
      "test.throw",
      [](const std::vector<std::uint8_t>& payload)
          -> qcore::result<std::vector<std::uint8_t>> {
        (void)payload;
        throw 42;
      }).has_value());
  const envelope response =
      MustDispatch(router, MakeRequest(3, "test.throw"));
  EXPECT_EQ(response.flags, kFlagError);
  EXPECT_EQ(StringOf(response.payload), "handler_failed");
}

TEST(RouterDispatch, ThrowingValidatorBecomesBadPayload) {
  router router;
  ASSERT_TRUE(router.register_handler(
      "test.throw",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      },
      [](const std::vector<std::uint8_t>& payload) -> bool {
        (void)payload;
        throw 42;
      }).has_value());
  const envelope response =
      MustDispatch(router, MakeRequest(3, "test.throw", {1}));
  EXPECT_EQ(response.flags, kFlagError);
  EXPECT_EQ(StringOf(response.payload), "bad_payload");
}

TEST(RouterDispatch, NonRequestIsRejected) {
  router router;
  const auto response = router.dispatch(MakeEvent("test.event"));
  ASSERT_FALSE(response.has_value());
  EXPECT_EQ(response.error().code, qcore::errors::kInvalidArgument);
}

TEST(RouterEvent, MakeEventShape) {
  router router;
  auto event = router.make_event("test.event", BytesOf("ping"));
  ASSERT_TRUE(event.has_value());
  const envelope& made = event.value();
  EXPECT_EQ(made.kind, message_kind::event);
  EXPECT_EQ(made.flags, 0);
  EXPECT_EQ(made.correlation_id, kReservedCorrelationId);
  EXPECT_EQ(made.type, "test.event");
  EXPECT_EQ(StringOf(made.payload), "ping");
}

TEST(RouterEvent, MakeEventBadType) {
  router router;
  const auto event = router.make_event("", {});
  ASSERT_FALSE(event.has_value());
  EXPECT_EQ(event.error().code, qcore::errors::kInvalidArgument);
}

TEST(RouterEvent, SubscribeAndDeliver) {
  router router;
  std::vector<envelope> received;
  ASSERT_TRUE(router.subscribe(
      "test.event",
      [&received](const envelope& event) { received.push_back(event); })
                  .has_value());
  const auto delivered =
      router.deliver_event(MakeEvent("test.event", BytesOf("data")));
  EXPECT_TRUE(delivered.has_value());
  ASSERT_EQ(received.size(), 1U);
  EXPECT_EQ(received[0].type, "test.event");
  EXPECT_EQ(StringOf(received[0].payload), "data");
}

TEST(RouterEvent, MultipleSubscribersInOrder) {
  router router;
  std::vector<int> order;
  ASSERT_TRUE(router.subscribe(
      "test.event",
      [&order](const envelope& event) {
        (void)event;
        order.push_back(1);
      }).has_value());
  ASSERT_TRUE(router.subscribe(
      "test.event",
      [&order](const envelope& event) {
        (void)event;
        order.push_back(2);
      }).has_value());
  ASSERT_TRUE(router.deliver_event(MakeEvent("test.event")).has_value());
  EXPECT_EQ(order, std::vector<int>({1, 2}));
}

TEST(RouterEvent, UnknownTypeDroppedSilently) {
  router router;
  const auto delivered =
      router.deliver_event(MakeEvent("nobody.listens"));
  EXPECT_TRUE(delivered.has_value());
}

TEST(RouterEvent, DeliverNonEventRejected) {
  router router;
  const auto delivered =
      router.deliver_event(MakeRequest(1, "test.request"));
  ASSERT_FALSE(delivered.has_value());
  EXPECT_EQ(delivered.error().code, qcore::errors::kInvalidArgument);
}

TEST(RouterEvent, ThrowingSubscriberCannotEscape) {
  router router;
  bool second_called = false;
  ASSERT_TRUE(router.subscribe(
      "test.event",
      [](const envelope& event) {
        (void)event;
        throw 42;
      }).has_value());
  ASSERT_TRUE(router.subscribe(
      "test.event",
      [&second_called](const envelope& event) {
        (void)event;
        second_called = true;
      }).has_value());
  const auto delivered =
      router.deliver_event(MakeEvent("test.event"));
  EXPECT_TRUE(delivered.has_value());
  EXPECT_TRUE(second_called);
}

TEST(RouterEvent, SubscribeDuringDeliverySeesNextEventOnly) {
  // Threading-contract snapshot rule (docs/IPC_THREADING_CONTRACT.md):
  // deliver_event snapshots the subscriber list before invoking, so a
  // callback that subscribes a new callback does not affect the
  // in-flight event — the new subscriber only sees the NEXT event —
  // and every snapshot subscriber is invoked exactly once. (There is
  // no unsubscribe API, so the unsubscribe half has no test; the
  // throwing-subscriber path is covered by
  // ThrowingSubscriberCannotEscape.) Renamed from
  // SubscribeDuringDeliverySeesOnlyNextEvent in the v0.2.1 urgent
  // wave so the test name matches the contract's wording.
  router router;
  int first_calls = 0;
  int late_calls = 0;
  ASSERT_TRUE(router.subscribe(
      "test.event",
      [&router, &first_calls, &late_calls](const envelope& event) {
        (void)event;
        ++first_calls;
        // Subscribe a second callback mid-delivery: it must NOT be
        // called for this event (the snapshot was already taken).
        const auto subscribed = router.subscribe(
            "test.event",
            [&late_calls](const envelope& event) {
              (void)event;
              ++late_calls;
            });
        EXPECT_TRUE(subscribed.has_value());
      }).has_value());
  ASSERT_TRUE(router.deliver_event(MakeEvent("test.event")).has_value());
  EXPECT_EQ(first_calls, 1);
  EXPECT_EQ(late_calls, 0);
  // The next event reaches both subscribers (the first one subscribes
  // a third callback mid-delivery again; it only sees later events).
  ASSERT_TRUE(router.deliver_event(MakeEvent("test.event")).has_value());
  EXPECT_EQ(first_calls, 2);
  EXPECT_EQ(late_calls, 1);
}

TEST(RouterEvent, SubscribeBadTypeRejected) {
  router router;
  const auto subscribed = router.subscribe(
      "", [](const envelope& event) { (void)event; });
  ASSERT_FALSE(subscribed.has_value());
  EXPECT_EQ(subscribed.error().code, qcore::errors::kInvalidArgument);
}

// IPC-13 (defect sweep Commit 8): a throwing handler is logged as a
// warning (distinctly from an ordinary handler failure), still
// answers handler_failed, and registration during dispatch is
// rejected.
TEST(RouterDispatch, RouterLogsHandlerException) {
  qcore::logging::logger_options log_options;
  log_options.min_level = qcore::logging::level::trace;
  log_options.console_sink = false;
  log_options.debugger_sink = false;
  qcore::logging::logger log(log_options);
  router r(&log);
  ASSERT_TRUE(r.register_handler(
                  "demo.boom",
                  [](const std::vector<std::uint8_t>&)
                      -> qcore::result<std::vector<std::uint8_t>> {
                    throw std::runtime_error("kaboom-secret-text");
                  })
                  .has_value());
  envelope request;
  request.kind = message_kind::request;
  request.correlation_id = 7;
  request.type = "demo.boom";
  request.payload = {1};
  const auto response = r.dispatch(request);
  ASSERT_TRUE(response.has_value());
  EXPECT_NE(response.value().flags & kFlagError, 0U);
  const auto records = log.recent_breadcrumbs(16);
  bool saw_throw_warning = false;
  for (const auto& rec : records) {
    if (rec.message.find("handler threw") != std::string::npos) {
      saw_throw_warning = true;
      EXPECT_EQ(rec.severity, qcore::logging::level::warning);
    }
    // The exception text must never reach the log.
    EXPECT_EQ(rec.message.find("kaboom"), std::string::npos);
  }
  EXPECT_TRUE(saw_throw_warning);

  // Registration from inside a handler (during dispatch) is rejected.
  router r2(&log);
  qcore::result<void> inner = qcore::result<void>::ok();
  ASSERT_TRUE(r2.register_handler(
                  "demo.outer",
                  [&r2, &inner](const std::vector<std::uint8_t>&) {
                    inner = r2.register_handler(
                        "demo.inner",
                        [](const std::vector<std::uint8_t>& payload) {
                          return qcore::result<
                              std::vector<std::uint8_t>>::ok(payload);
                        });
                    return qcore::result<std::vector<std::uint8_t>>::ok(
                        std::vector<std::uint8_t>{});
                  })
                  .has_value());
  envelope outer;
  outer.kind = message_kind::request;
  outer.correlation_id = 8;
  outer.type = "demo.outer";
  const auto outer_response = r2.dispatch(outer);
  ASSERT_TRUE(outer_response.has_value());
  EXPECT_FALSE(inner.has_value());
  EXPECT_EQ(inner.error().code, qcore::errors::kInvalidArgument);
}

}  // namespace
