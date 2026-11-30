// GTest suite for qcore::ipc channel (Phase 04, Step 1). Pins the
// connection FSM (handshake, request/response, timeouts, heartbeats,
// reconnection with backoff, crash-loop stop, close) over a loopback
// harness: two channels (host + worker roles) connected by pumping
// bytes between them, driven by a manual clock.
#include "gtest/gtest.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/channel.hpp"
#include "qcore/ipc/framing.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"

namespace {

using namespace qcore::ipc;

// Manual clock: the test advances time explicitly; no sleeps.
class manual_clock : public clock_source {
 public:
  std::chrono::steady_clock::time_point now() const noexcept override {
    return now_;
  }
  void advance(std::chrono::milliseconds delta) { now_ += delta; }

 private:
  std::chrono::steady_clock::time_point now_{};
};

std::vector<std::uint8_t> BytesOf(const std::string& text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::string StringOf(const std::vector<std::uint8_t>& bytes) {
  return std::string(bytes.begin(), bytes.end());
}

struct endpoint {
  std::shared_ptr<manual_clock> clock = std::make_shared<manual_clock>();
  std::shared_ptr<deterministic_token_source> tokens =
      std::make_shared<deterministic_token_source>();
  std::shared_ptr<default_authorizer> authorizer;
  router router_;
  std::unique_ptr<channel> chan;
  std::map<std::uint64_t, qcore::result<envelope>> responses;
  std::vector<envelope> events;
};

// Builds one endpoint. `peer_role` is the role of the OTHER end (the
// authorizer on this side governs what the peer may call); `allowlist`
// is this side's worker allowlist (types a worker peer may call).
std::unique_ptr<endpoint> make_endpoint(role peer_role,
                                        std::vector<std::string> allowlist = {}) {
  auto ep = std::make_unique<endpoint>();
  ep->authorizer =
      std::make_shared<default_authorizer>(std::move(allowlist));
  endpoint* raw = ep.get();
  // Default-construct then assign: a designated initializer here
  // trips -Wmissing-field-initializers for the omitted members.
  channel_options options;
  options.peer_role = peer_role;
  auto created = channel::create(
      options, ep->clock, ep->tokens, ep->authorizer, &ep->router_,
      [raw](std::uint64_t id, qcore::result<envelope> outcome) {
        raw->responses.emplace(id, std::move(outcome));
      });
  EXPECT_TRUE(created.has_value()) << created.error().to_string();
  if (!created.has_value()) {
    return nullptr;
  }
  ep->chan = std::move(created).take_value();
  return ep;
}

// Moves bytes between two endpoints until neither has outbound bytes.
void pump(endpoint& a, endpoint& b) {
  for (int i = 0; i < 100; ++i) {
    bool moved = false;
    if (a.chan->has_outbound()) {
      const std::vector<std::uint8_t> bytes = a.chan->take_outbound();
      const auto fed = b.chan->on_bytes_received(bytes.data(), bytes.size());
      EXPECT_TRUE(fed.has_value()) << fed.error().to_string();
      moved = true;
    }
    if (b.chan->has_outbound()) {
      const std::vector<std::uint8_t> bytes = b.chan->take_outbound();
      const auto fed = a.chan->on_bytes_received(bytes.data(), bytes.size());
      EXPECT_TRUE(fed.has_value()) << fed.error().to_string();
      moved = true;
    }
    if (!moved) {
      break;
    }
  }
}

// Connects a host/worker pair (host authorizes the worker for
// "host.echo"; the worker authorizes the host for everything).
void connect_pair(endpoint& host, endpoint& worker) {
  ASSERT_TRUE(host.chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker.chan->on_transport_connected().has_value());
  ASSERT_TRUE(host.chan->begin_handshake().has_value());
  ASSERT_TRUE(worker.chan->begin_handshake().has_value());
  pump(host, worker);
  ASSERT_EQ(host.chan->state(), channel_state::connected);
  ASSERT_EQ(worker.chan->state(), channel_state::connected);
  ASSERT_TRUE(host.chan->handshake_complete());
  ASSERT_TRUE(worker.chan->handshake_complete());
}

std::unique_ptr<endpoint> make_host() {
  return make_endpoint(role::worker, {"host.echo"});
}

std::unique_ptr<endpoint> make_worker() {
  return make_endpoint(role::host, {});
}

// Registers an echo handler on the worker for "worker.echo".
void register_worker_echo(endpoint& worker) {
  ASSERT_TRUE(worker.router_.register_handler(
      "worker.echo",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      }).has_value());
}

TEST(ChannelCreate, ValidatesOptions) {
  auto clock = std::make_shared<manual_clock>();
  auto tokens = std::make_shared<deterministic_token_source>();
  auto auth = std::make_shared<default_authorizer>();
  router router;
  const auto callback =
      [](std::uint64_t id, const qcore::result<envelope>& outcome) {
        (void)id;
        (void)outcome;
      };

  channel_options bad_limits;
  bad_limits.limits.max_frame_bytes = 0;
  EXPECT_FALSE(channel::create(bad_limits, clock, tokens, auth, &router,
                               callback).has_value());

  channel_options bad_timeout;
  bad_timeout.timeouts.request_timeout = std::chrono::milliseconds{0};
  EXPECT_FALSE(channel::create(bad_timeout, clock, tokens, auth, &router,
                               callback).has_value());

  channel_options bad_interval;
  bad_interval.timeouts.heartbeat_interval = std::chrono::milliseconds{0};
  EXPECT_FALSE(channel::create(bad_interval, clock, tokens, auth, &router,
                               callback).has_value());

  channel_options bad_threshold;
  bad_threshold.timeouts.heartbeat_miss_threshold = 0;
  EXPECT_FALSE(channel::create(bad_threshold, clock, tokens, auth, &router,
                               callback).has_value());

  channel_options bad_delay;
  bad_delay.timeouts.reconnect_base_delay = std::chrono::milliseconds{0};
  EXPECT_FALSE(channel::create(bad_delay, clock, tokens, auth, &router,
                               callback).has_value());

  channel_options bad_max_delay;
  bad_max_delay.timeouts.reconnect_base_delay =
      std::chrono::milliseconds{1000};
  bad_max_delay.timeouts.reconnect_max_delay =
      std::chrono::milliseconds{100};
  EXPECT_FALSE(channel::create(bad_max_delay, clock, tokens, auth, &router,
                               callback).has_value());

  EXPECT_FALSE(channel::create(channel_options{}, nullptr, tokens, auth,
                               &router, callback).has_value());
  EXPECT_FALSE(channel::create(channel_options{}, clock, nullptr, auth,
                               &router, callback).has_value());
  EXPECT_FALSE(channel::create(channel_options{}, clock, tokens, auth,
                               &router, channel::response_callback{})
      .has_value());

  // A null authorizer is replaced with a default (deny worker all).
  const auto created = channel::create(channel_options{}, clock, tokens,
                                       nullptr, &router, callback);
  EXPECT_TRUE(created.has_value());
}

TEST(ChannelCreate, InitialStateIsDisconnected) {
  auto ep = make_host();
  ASSERT_NE(ep, nullptr);
  EXPECT_EQ(ep->chan->state(), channel_state::disconnected);
  EXPECT_FALSE(ep->chan->handshake_complete());
  EXPECT_EQ(ep->chan->next_correlation_id(), 1U);
  EXPECT_EQ(ep->chan->pending_count(), 0U);
}

TEST(ChannelHandshake, HappyPath) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
}

TEST(ChannelHandshake, PeerBeatsUsToIt) {
  // Only the worker initiates; the host answers from the connecting
  // state when the worker's handshake arrives. Both must still end
  // connected (no second handshake is ever sent).
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  pump(*host, *worker);
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_EQ(worker->chan->state(), channel_state::connected);
}

TEST(ChannelHandshake, InvalidTokenClosesChannel) {
  auto host = make_host();
  ASSERT_NE(host, nullptr);
  // The worker uses a different fixed token than the host: build its
  // endpoint from scratch with a mismatched token source.
  session_token other{};
  other.fill(0xFF);
  auto worker2 = std::make_unique<endpoint>();
  worker2->tokens = std::make_shared<deterministic_token_source>(other);
  worker2->authorizer = std::make_shared<default_authorizer>();
  endpoint* raw = worker2.get();
  channel_options options;
  options.peer_role = role::host;
  auto created = channel::create(
      options, worker2->clock, worker2->tokens, worker2->authorizer,
      &worker2->router_,
      [raw](std::uint64_t id, qcore::result<envelope> outcome) {
        raw->responses.emplace(id, std::move(outcome));
      });
  ASSERT_TRUE(created.has_value());
  worker2->chan = std::move(created).take_value();

  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker2->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker2->chan->begin_handshake().has_value());
  // The host receives the worker's wrong token and closes; the worker
  // receives the host's (different) token and closes too.
  const std::vector<std::uint8_t> host_bytes = host->chan->take_outbound();
  const auto fed = worker2->chan->on_bytes_received(host_bytes.data(),
                                                    host_bytes.size());
  ASSERT_FALSE(fed.has_value());
  EXPECT_EQ(fed.error().code, errors::kIpcInvalidToken);
  EXPECT_EQ(worker2->chan->state(), channel_state::closed);
}

TEST(ChannelRequest, HappyPathEchoesCorrelationId) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  register_worker_echo(*worker);
  connect_pair(*host, *worker);

  const auto first = host->chan->send_request("worker.echo", BytesOf("a"));
  const auto second = host->chan->send_request("worker.echo", BytesOf("b"));
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  const std::uint64_t first_id = first.value();
  const std::uint64_t second_id = second.value();
  EXPECT_EQ(first_id, 1U);
  EXPECT_EQ(second_id, 2U);
  EXPECT_EQ(host->chan->pending_count(), 2U);
  pump(*host, *worker);
  EXPECT_EQ(host->chan->pending_count(), 0U);

  const auto found_first = host->responses.find(first_id);
  const auto found_second = host->responses.find(second_id);
  ASSERT_TRUE(found_first != host->responses.end());
  ASSERT_TRUE(found_second != host->responses.end());
  const qcore::result<envelope>& first_outcome = found_first->second;
  const qcore::result<envelope>& second_outcome = found_second->second;
  ASSERT_TRUE(first_outcome.has_value());
  ASSERT_TRUE(second_outcome.has_value());
  const envelope& first_response = first_outcome.value();
  const envelope& second_response = second_outcome.value();
  EXPECT_EQ(first_response.correlation_id, first_id);
  EXPECT_EQ(StringOf(first_response.payload), "a");
  EXPECT_EQ(first_response.flags, kFlagAck);
  EXPECT_EQ(second_response.correlation_id, second_id);
  EXPECT_EQ(StringOf(second_response.payload), "b");
}

TEST(ChannelRequest, BeforeHandshakeIsRejected) {
  auto host = make_host();
  ASSERT_NE(host, nullptr);
  const auto sent = host->chan->send_request("worker.echo", {});
  ASSERT_FALSE(sent.has_value());
  EXPECT_EQ(sent.error().code, errors::kIpcNotConnected);
}

TEST(ChannelRequest, FrameBeforeHandshakeClosesChannel) {
  auto host = make_host();
  ASSERT_NE(host, nullptr);
  envelope request;
  request.kind = message_kind::request;
  request.correlation_id = 1;
  request.type = "worker.echo";
  auto bytes = encode_frame(request);
  ASSERT_TRUE(bytes.has_value());
  const std::vector<std::uint8_t>& wire = bytes.value();
  const auto fed = host->chan->on_bytes_received(wire.data(), wire.size());
  ASSERT_FALSE(fed.has_value());
  EXPECT_EQ(fed.error().code, errors::kIpcHandshakeRequired);
  EXPECT_EQ(host->chan->state(), channel_state::closed);
}

TEST(ChannelRequest, OversizePayloadRejected) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  // The multiplication is done in std::size_t (see CustomMaxFrameOnDecoder).
  const std::vector<std::uint8_t> big(
      static_cast<std::size_t>(2) * 1024 * 1024, 0xAB);
  const auto sent = host->chan->send_request("worker.echo", big);
  ASSERT_FALSE(sent.has_value());
  EXPECT_EQ(sent.error().code, errors::kIpcFrameTooLarge);
  EXPECT_EQ(host->chan->pending_count(), 0U);
}

TEST(ChannelRequest, Timeout) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  const auto sent = host->chan->send_request("worker.echo", BytesOf("x"));
  ASSERT_TRUE(sent.has_value());
  const std::uint64_t id = sent.value();
  // No pump: the worker never sees the request.
  host->clock->advance(std::chrono::milliseconds{4999});
  host->chan->tick();
  EXPECT_TRUE(host->responses.empty());
  host->clock->advance(std::chrono::milliseconds{2});
  host->chan->tick();
  const auto found = host->responses.find(id);
  ASSERT_TRUE(found != host->responses.end());
  const qcore::result<envelope>& outcome = found->second;
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code, errors::kIpcTimeout);
  EXPECT_EQ(host->chan->pending_count(), 0U);
}

TEST(ChannelRequest, UnknownCorrelationIdDropped) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  envelope stray;
  stray.kind = message_kind::response;
  stray.flags = kFlagAck;
  stray.correlation_id = 999;
  stray.type = "worker.echo";
  auto bytes = encode_frame(stray);
  ASSERT_TRUE(bytes.has_value());
  const std::vector<std::uint8_t>& wire = bytes.value();
  const auto fed = host->chan->on_bytes_received(wire.data(), wire.size());
  EXPECT_TRUE(fed.has_value());
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_TRUE(host->responses.empty());
}

TEST(ChannelAuth, UnauthorizedType) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  // The worker calls a type the host's authorizer does not allow for
  // the worker role ("host.echo" is allowlisted; "host.secret" is not).
  const auto sent = worker->chan->send_request("host.secret", {});
  ASSERT_TRUE(sent.has_value());
  const std::uint64_t id = sent.value();
  pump(*host, *worker);
  const auto found = worker->responses.find(id);
  ASSERT_TRUE(found != worker->responses.end());
  const qcore::result<envelope>& outcome = found->second;
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code, errors::kIpcUnauthorized);
}

TEST(ChannelAuth, AllowlistedTypePasses) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  ASSERT_TRUE(host->router_.register_handler(
      "host.echo",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      }).has_value());
  connect_pair(*host, *worker);
  const auto sent = worker->chan->send_request("host.echo", BytesOf("hi"));
  ASSERT_TRUE(sent.has_value());
  const std::uint64_t id = sent.value();
  pump(*host, *worker);
  const auto found = worker->responses.find(id);
  ASSERT_TRUE(found != worker->responses.end());
  const qcore::result<envelope>& outcome = found->second;
  ASSERT_TRUE(outcome.has_value());
  const envelope& response = outcome.value();
  EXPECT_EQ(StringOf(response.payload), "hi");
}

TEST(ChannelEvent, Delivery) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  ASSERT_TRUE(worker->router_.subscribe(
      "host.event",
      [&worker](const envelope& event) { worker->events.push_back(event); })
                  .has_value());
  connect_pair(*host, *worker);
  ASSERT_TRUE(host->chan->send_event("host.event", BytesOf("boom"))
                  .has_value());
  pump(*host, *worker);
  ASSERT_EQ(worker->events.size(), 1U);
  EXPECT_EQ(worker->events[0].type, "host.event");
  EXPECT_EQ(worker->events[0].correlation_id, kReservedCorrelationId);
  EXPECT_EQ(StringOf(worker->events[0].payload), "boom");
}

TEST(ChannelHeartbeat, MissThresholdReconnects) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  // Silence: advance both clocks without pumping any bytes.
  for (int i = 0; i < 3; ++i) {
    host->clock->advance(std::chrono::milliseconds{1000});
    worker->clock->advance(std::chrono::milliseconds{1000});
    host->chan->tick();
    worker->chan->tick();
  }
  EXPECT_EQ(host->chan->heartbeat_misses(), 3U);
  EXPECT_EQ(host->chan->state(), channel_state::reconnecting);
  EXPECT_EQ(worker->chan->state(), channel_state::reconnecting);
}

TEST(ChannelHeartbeat, HeartbeatsKeepChannelAlive) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  // Ten seconds of heartbeats, pumped each half-second.
  for (int i = 0; i < 20; ++i) {
    host->clock->advance(std::chrono::milliseconds{500});
    worker->clock->advance(std::chrono::milliseconds{500});
    host->chan->tick();
    worker->chan->tick();
    pump(*host, *worker);
  }
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_EQ(worker->chan->state(), channel_state::connected);
  EXPECT_EQ(host->chan->heartbeat_misses(), 0U);
  EXPECT_EQ(worker->chan->heartbeat_misses(), 0U);
}

TEST(ChannelReconnect, BackoffSequence) {
  auto host = make_host();
  ASSERT_NE(host, nullptr);
  EXPECT_EQ(host->chan->reconnect_delay_for_attempt(0),
            std::chrono::milliseconds{100});
  EXPECT_EQ(host->chan->reconnect_delay_for_attempt(1),
            std::chrono::milliseconds{200});
  EXPECT_EQ(host->chan->reconnect_delay_for_attempt(2),
            std::chrono::milliseconds{400});
  EXPECT_EQ(host->chan->reconnect_delay_for_attempt(3),
            std::chrono::milliseconds{800});
  EXPECT_EQ(host->chan->reconnect_delay_for_attempt(4),
            std::chrono::milliseconds{1600});
  EXPECT_EQ(host->chan->reconnect_delay_for_attempt(5),
            std::chrono::milliseconds{3200});
  EXPECT_EQ(host->chan->reconnect_delay_for_attempt(6),
            std::chrono::milliseconds{5000});
  EXPECT_EQ(host->chan->reconnect_delay_for_attempt(100),
            std::chrono::milliseconds{5000});
}

TEST(ChannelReconnect, ReconnectDueFlag) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  worker->chan->on_transport_disconnected();
  EXPECT_EQ(worker->chan->state(), channel_state::reconnecting);
  EXPECT_FALSE(worker->chan->reconnect_due());
  worker->clock->advance(std::chrono::milliseconds{99});
  worker->chan->tick();
  EXPECT_FALSE(worker->chan->reconnect_due());
  worker->clock->advance(std::chrono::milliseconds{1});
  worker->chan->tick();
  EXPECT_TRUE(worker->chan->reconnect_due());
}

TEST(ChannelReconnect, HappyPath) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  register_worker_echo(*worker);
  connect_pair(*host, *worker);

  // The worker's transport dies. The host notices through missed
  // heartbeats; both sides end up reconnecting.
  worker->chan->on_transport_disconnected();
  for (int i = 0; i < 3; ++i) {
    host->clock->advance(std::chrono::milliseconds{1000});
    worker->clock->advance(std::chrono::milliseconds{1000});
    host->chan->tick();
    worker->chan->tick();
  }
  ASSERT_EQ(host->chan->state(), channel_state::reconnecting);
  ASSERT_EQ(worker->chan->state(), channel_state::reconnecting);
  ASSERT_TRUE(worker->chan->reconnect_due());

  // The transport re-establishes the pipe on both sides.
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  pump(*host, *worker);
  ASSERT_EQ(host->chan->state(), channel_state::connected);
  ASSERT_EQ(worker->chan->state(), channel_state::connected);

  // Requests work again on the fresh session.
  const auto sent = host->chan->send_request("worker.echo", BytesOf("back"));
  ASSERT_TRUE(sent.has_value());
  const std::uint64_t id = sent.value();
  pump(*host, *worker);
  const auto found = host->responses.find(id);
  ASSERT_TRUE(found != host->responses.end());
  const qcore::result<envelope>& outcome = found->second;
  ASSERT_TRUE(outcome.has_value());
  const envelope& response = outcome.value();
  EXPECT_EQ(StringOf(response.payload), "back");
}

TEST(ChannelReconnect, CrashLoopStop) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  worker->chan->on_transport_disconnected();
  ASSERT_EQ(worker->chan->state(), channel_state::reconnecting);
  for (int i = 0; i < 5; ++i) {
    worker->chan->on_reconnect_failed();
  }
  EXPECT_EQ(worker->chan->state(), channel_state::closed);
  EXPECT_EQ(worker->chan->reconnect_attempts(), 5U);
  EXPECT_EQ(worker->chan->consecutive_failures(), 5U);
  // A closed channel stays closed: no further reconnects.
  worker->clock->advance(std::chrono::milliseconds{60000});
  worker->chan->tick();
  EXPECT_EQ(worker->chan->state(), channel_state::closed);
  EXPECT_FALSE(worker->chan->reconnect_due());
}

TEST(ChannelClose, FailsPendingRequests) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  const auto sent = host->chan->send_request("worker.echo", {});
  ASSERT_TRUE(sent.has_value());
  const std::uint64_t id = sent.value();
  host->chan->close();
  EXPECT_EQ(host->chan->state(), channel_state::closed);
  const auto found = host->responses.find(id);
  ASSERT_TRUE(found != host->responses.end());
  const qcore::result<envelope>& outcome = found->second;
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code, errors::kIpcNotConnected);
  // Close is idempotent and terminal.
  host->chan->close();
  EXPECT_EQ(host->chan->state(), channel_state::closed);
  const auto again = host->chan->send_request("worker.echo", {});
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error().code, errors::kIpcNotConnected);
}

TEST(ChannelClose, DoubleHandshakeRejected) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  envelope second_handshake;
  second_handshake.kind = message_kind::handshake;
  second_handshake.type = std::string(kHandshakeType);
  const session_token token =
      deterministic_token_source::default_token();
  second_handshake.payload.assign(token.begin(), token.end());
  auto bytes = encode_frame(second_handshake);
  ASSERT_TRUE(bytes.has_value());
  const std::vector<std::uint8_t>& wire = bytes.value();
  const auto fed = host->chan->on_bytes_received(wire.data(), wire.size());
  ASSERT_FALSE(fed.has_value());
  EXPECT_EQ(fed.error().code, errors::kIpcBadEnvelope);
  EXPECT_EQ(host->chan->state(), channel_state::closed);
}

TEST(ChannelPid, ValidatePeerPid) {
  channel_options options;
  options.expected_peer_pid = 1234;
  auto clock = std::make_shared<manual_clock>();
  auto tokens = std::make_shared<deterministic_token_source>();
  auto auth = std::make_shared<default_authorizer>();
  router router;
  const auto created = channel::create(
      options, clock, tokens, auth, &router,
      [](std::uint64_t id, const qcore::result<envelope>& outcome) {
        (void)id;
        (void)outcome;
      });
  ASSERT_TRUE(created.has_value());
  const std::unique_ptr<channel>& chan = created.value();
  EXPECT_TRUE(chan->validate_peer_pid(1234).has_value());
  const auto mismatch = chan->validate_peer_pid(999);
  ASSERT_FALSE(mismatch.has_value());
  EXPECT_EQ(mismatch.error().code, errors::kIpcPeerMismatch);
}

TEST(ChannelPid, UnsetPidAcceptsAnything) {
  auto ep = make_host();
  ASSERT_NE(ep, nullptr);
  EXPECT_TRUE(ep->chan->validate_peer_pid(1).has_value());
  EXPECT_TRUE(ep->chan->validate_peer_pid(4294967295U).has_value());
}

TEST(ChannelState, Names) {
  EXPECT_EQ(channel_state_name(channel_state::disconnected),
            "disconnected");
  EXPECT_EQ(channel_state_name(channel_state::connecting), "connecting");
  EXPECT_EQ(channel_state_name(channel_state::handshaking), "handshaking");
  EXPECT_EQ(channel_state_name(channel_state::connected), "connected");
  EXPECT_EQ(channel_state_name(channel_state::reconnecting),
            "reconnecting");
  EXPECT_EQ(channel_state_name(channel_state::closed), "closed");
}

}  // namespace
