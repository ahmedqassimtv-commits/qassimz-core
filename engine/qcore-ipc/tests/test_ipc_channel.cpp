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
#include <set>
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
  std::map<std::uint64_t, qcore::result<envelope>> responses;
  std::vector<envelope> events;
  // The channel is declared LAST so it is destroyed FIRST: the
  // response callback writes into `responses`, so the channel must
  // never outlive the state its callbacks touch. (The destructor
  // itself no longer invokes callbacks — this order is defense in
  // depth for any future callback path during teardown.)
  std::unique_ptr<channel> chan;
};

// Builds one endpoint. `peer_role` is the role of the OTHER end (the
// authorizer on this side governs what the peer may call); `allowlist`
// is this side's worker allowlist (types a worker peer may call).
std::unique_ptr<endpoint> make_endpoint_with_options(
    role peer_role, std::vector<std::string> allowlist,
    channel_options options,
    std::vector<std::string> event_allowlist = {}) {
  auto ep = std::make_unique<endpoint>();
  ep->authorizer = std::make_shared<default_authorizer>(
      std::move(allowlist), std::move(event_allowlist));
  endpoint* raw = ep.get();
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

std::unique_ptr<endpoint> make_endpoint(
    role peer_role, std::vector<std::string> allowlist = {},
    std::vector<std::string> event_allowlist = {}) {
  // Default-construct then assign: a designated initializer here
  // trips -Wmissing-field-initializers for the omitted members.
  channel_options options;
  return make_endpoint_with_options(peer_role, std::move(allowlist),
                                    options,
                                    std::move(event_allowlist));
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

// Moves bytes one way only: from -> to. The reverse direction is left
// queued, which lets a test cancel a request after the peer dispatched
// it but before the response comes back.
void pump_one_way(endpoint& from, endpoint& to) {
  for (int i = 0; i < 100; ++i) {
    if (!from.chan->has_outbound()) {
      break;
    }
    const std::vector<std::uint8_t> bytes = from.chan->take_outbound();
    const auto fed = to.chan->on_bytes_received(bytes.data(), bytes.size());
    EXPECT_TRUE(fed.has_value()) << fed.error().to_string();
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

// IPC-01 (defect sweep Commit 2): an event from a peer whose role is
// not authorized for that event type must be rejected before delivery
// — the subscriber is never invoked — and the channel stays up (the
// rejection drops the event, it does not tear the session down).
// IPC-03 (defect sweep Commit 7): a peer that connects and stays
// silent must not hold the channel in connecting/handshaking
// forever — at the handshake deadline the channel closes.
TEST(ChannelHandshake, HandshakeTimeoutClosesChannel) {
  // Initiator side: handshake sent, peer never answers.
  {
    auto host = make_endpoint(role::worker);
    ASSERT_TRUE(host->chan->on_transport_connected().has_value());
    ASSERT_TRUE(host->chan->begin_handshake().has_value());
    EXPECT_EQ(host->chan->state(), channel_state::handshaking);
    // Just before the deadline: still handshaking.
    host->clock->advance(std::chrono::milliseconds{4999});
    host->chan->tick();
    EXPECT_EQ(host->chan->state(), channel_state::handshaking);
    // At/past the deadline: closed.
    host->clock->advance(std::chrono::milliseconds{2});
    host->chan->tick();
    EXPECT_EQ(host->chan->state(), channel_state::closed);
  }
  // Responder side: connected, peer never even sends a handshake.
  {
    auto worker = make_endpoint(role::host);
    ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
    EXPECT_EQ(worker->chan->state(), channel_state::connecting);
    worker->clock->advance(std::chrono::milliseconds{5001});
    worker->chan->tick();
    EXPECT_EQ(worker->chan->state(), channel_state::closed);
  }
  // A handshake completed inside the deadline is unaffected, and
  // the deadline does not fire after connection.
  {
    auto host = make_endpoint(role::worker);
    auto worker = make_endpoint(role::host);
    ASSERT_TRUE(host->chan->on_transport_connected().has_value());
    ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
    ASSERT_TRUE(host->chan->begin_handshake().has_value());
    ASSERT_TRUE(worker->chan->begin_handshake().has_value());
    host->clock->advance(std::chrono::milliseconds{4999});
    worker->clock->advance(std::chrono::milliseconds{4999});
    pump(*host, *worker);
    EXPECT_EQ(host->chan->state(), channel_state::connected);
    EXPECT_EQ(worker->chan->state(), channel_state::connected);
    host->clock->advance(std::chrono::milliseconds{60000});
    host->chan->tick();
    EXPECT_NE(host->chan->state(), channel_state::closed);
  }
}

// IPC-09 (defect sweep Commit 8): a response whose type does not
// match the recorded request type fails the pending request with
// kIpcBadEnvelope instead of being delivered as its result.
TEST(ChannelReply, ReplyTypeMismatchRejected) {
  auto host = make_endpoint(role::worker);
  auto worker = make_endpoint(role::host);
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  pump(*host, *worker);
  ASSERT_EQ(host->chan->state(), channel_state::connected);

  const auto sent = host->chan->send_request("demo.echo", {1});
  ASSERT_TRUE(sent.has_value());
  // Deliver the request to the worker, then forge a reply with a
  // different type but the right correlation id.
  const std::vector<std::uint8_t> request_bytes = host->chan->take_outbound();
  ASSERT_TRUE(worker->chan->on_bytes_received(request_bytes.data(),
                                              request_bytes.size())
                  .has_value());
  envelope forged;
  forged.kind = message_kind::response;
  forged.flags = kFlagAck;
  forged.correlation_id = sent.value();
  forged.type = "demo.other";
  forged.payload = {9, 9, 9};
  ipc_options opts;
  const auto encoded = encode_frame(forged, opts);
  ASSERT_TRUE(encoded.has_value());
  ASSERT_TRUE(host->chan->on_bytes_received(encoded.value().data(),
                                            encoded.value().size())
                  .has_value());
  ASSERT_EQ(host->responses.size(), 1U);
  const auto& outcome = host->responses.begin()->second;
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code, qcore::ipc::errors::kIpcBadEnvelope);
  // Channel stays up for the next request.
  EXPECT_EQ(host->chan->state(), channel_state::connected);
}

// IPC-10: peer error text is sanitized (control chars replaced) and
// truncated to 128 chars; the mapped code survives.
TEST(ChannelReply, PeerErrorMessageSanitizedAndTruncated) {
  auto host = make_endpoint(role::worker);
  auto worker = make_endpoint(role::host);
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  pump(*host, *worker);
  ASSERT_EQ(host->chan->state(), channel_state::connected);

  const auto sent = host->chan->send_request("demo.echo", {1});
  ASSERT_TRUE(sent.has_value());
  const std::vector<std::uint8_t> request_bytes = host->chan->take_outbound();
  ASSERT_TRUE(worker->chan->on_bytes_received(request_bytes.data(),
                                              request_bytes.size())
                  .has_value());
  envelope error_reply;
  error_reply.kind = message_kind::response;
  error_reply.flags = kFlagError;
  error_reply.correlation_id = sent.value();
  error_reply.type = "demo.echo";
  std::string nasty = "handler_failed\nINJECTED\r\t";
  nasty += std::string(400, 'x');
  error_reply.payload.assign(nasty.begin(), nasty.end());
  ipc_options opts;
  const auto encoded = encode_frame(error_reply, opts);
  ASSERT_TRUE(encoded.has_value());
  ASSERT_TRUE(host->chan->on_bytes_received(encoded.value().data(),
                                            encoded.value().size())
                  .has_value());
  ASSERT_EQ(host->responses.size(), 1U);
  const auto& outcome = host->responses.begin()->second;
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code, qcore::ipc::errors::kIpcHandlerFailed);
  EXPECT_LE(outcome.error().message.size(), 128U);
  EXPECT_EQ(outcome.error().message.find('\n'), std::string::npos);
  EXPECT_EQ(outcome.error().message.find('\r'), std::string::npos);
  EXPECT_EQ(outcome.error().message.find('\t'), std::string::npos);
}

// IPC-11: unsent outbound bytes dropped at disconnect are counted.
TEST(ChannelReconnect, ReconnectIncrementsDroppedOutboundCounter) {
  auto host = make_endpoint(role::worker);
  auto worker = make_endpoint(role::host);
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  pump(*host, *worker);
  ASSERT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_EQ(host->chan->dropped_outbound_bytes(), 0U);

  // Queue a request but never pump it out; disconnect drops it.
  ASSERT_TRUE(host->chan->send_request("demo.echo", {1, 2, 3}).has_value());
  ASSERT_TRUE(host->chan->has_outbound());
  host->chan->on_transport_disconnected();
  EXPECT_GT(host->chan->dropped_outbound_bytes(), 0U);
  EXPECT_FALSE(host->chan->has_outbound());
}

// IPC-12 (rate limit): frames over the inbound budget are dropped
// and counted; the channel stays up.
TEST(ChannelRateLimit, ExcessInboundFramesDropped) {
  channel_options options;
  options.max_inbound_frames_per_second = 3;
  auto host = make_endpoint_with_options(role::worker, {}, options,
                                         {"demo.event"});
  auto worker = make_endpoint(role::host);
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  pump(*host, *worker);
  ASSERT_EQ(host->chan->state(), channel_state::connected);
  // The handshake frames consumed part of the burst; refill fully.
  host->clock->advance(std::chrono::milliseconds{1000});
  const std::uint64_t limited_before = host->chan->rate_limited_frames();

  std::vector<envelope> delivered;
  ASSERT_TRUE(host->router_.subscribe("demo.event",
                                      [&delivered](const envelope& e) {
                                        delivered.push_back(e);
                                      })
                  .has_value());
  for (int i = 0; i < 6; ++i) {
    ASSERT_TRUE(worker->chan->send_event("demo.event", {1}).has_value());
  }
  pump(*host, *worker);
  EXPECT_EQ(delivered.size(), 3U);
  EXPECT_EQ(host->chan->rate_limited_frames(), limited_before + 3U);
  EXPECT_EQ(host->chan->state(), channel_state::connected);
}

// IPC-12 (token rotation): the session token is re-fetched per
// connection. Phase 1: both sides rotate -> reconnect succeeds.
// Phase 2: only the host rotates -> the handshake must FAIL (the
// host now presents the new token, the worker still expects the
// previous one). Pre-fix the cached token made phase 2 succeed.
// D-46: the by-value token copy a caller owns is wiped through
// wipe_session_token — every byte zeroed, the array stays usable.
// The production half drives the real handshake path: the wipe
// counter must advance at begin_handshake (fetched copy) and at
// process_handshake (fetched + received copies), so removing any
// production wipe fails this test.
TEST(ChannelAuth, D46_WipeSessionTokenZeroesBytes) {
  session_token token{};
  for (std::size_t i = 0; i < token.size(); ++i) {
    token[i] = static_cast<std::uint8_t>(0xA0 + i);
  }
  wipe_session_token(token);
  for (const std::uint8_t byte : token) {
    EXPECT_EQ(byte, 0);
  }

  auto host = make_endpoint(role::worker);
  auto worker = make_endpoint(role::host);
  const std::uint64_t wipes_before = wipe_session_token_count_for_test();
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  const std::uint64_t wipes_after_begin = wipe_session_token_count_for_test();
  EXPECT_GE(wipes_after_begin, wipes_before + 2);
  pump(*host, *worker);
  ASSERT_EQ(host->chan->state(), channel_state::connected);
  const std::uint64_t wipes_after_process =
      wipe_session_token_count_for_test();
  // process_handshake wipes the received copy on each side (the
  // fetched copy is already stored from begin_handshake).
  EXPECT_GE(wipes_after_process, wipes_after_begin + 2);
}

TEST(ChannelAuth, D46_PeerFirstHandshakeWipesFetchedTokenCopy) {
  // C5b: when the peer's handshake arrives before begin_handshake
  // (session_token_ still empty), process_handshake takes its
  // fetch branch: fetch a token, store it, wipe the by-value
  // fetched copy, then wipe the received copy after comparing.
  // Exactly two wipes happen inside that one call. Removing the
  // fetched-copy wipe drops the delta to one and this fails.
  struct counting_source final : token_source {
    int fetches = 0;
    qcore::result<session_token> next_token() override {
      ++fetches;
      return qcore::result<session_token>::ok(
          deterministic_token_source::default_token());
    }
  };
  auto host_source = std::make_shared<counting_source>();
  // Host endpoint on the counting source: the fetch branch must
  // be provably taken (fetches == 1), not the begin_handshake
  // path.
  auto host = [&] {
    auto ep = std::make_unique<endpoint>();
    ep->authorizer = std::make_shared<default_authorizer>();
    endpoint* raw = ep.get();
    channel_options options;
    options.peer_role = role::worker;
    auto created = channel::create(
        options, ep->clock, host_source, ep->authorizer, &ep->router_,
        [raw](std::uint64_t id, qcore::result<envelope> outcome) {
          raw->responses.emplace(id, std::move(outcome));
        });
    EXPECT_TRUE(created.has_value()) << created.error().to_string();
    ep->chan = std::move(created).take_value();
    return ep;
  }();
  auto worker = make_endpoint(role::host);
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  // The peer beats the host to it: only the worker begins.
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  const std::uint64_t wipes_before = wipe_session_token_count_for_test();
  pump_one_way(*worker, *host);
  const std::uint64_t wipes_after = wipe_session_token_count_for_test();
  EXPECT_EQ(host_source->fetches, 1);
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_TRUE(host->chan->test_session_token_engaged());
  // Fetched-copy wipe + received-copy wipe, both inside the
  // host's process_handshake call.
  EXPECT_EQ(wipes_after, wipes_before + 2);
}

TEST(ChannelReconnect, D32_TokenWipedAndRefetchedOnReconnect) {
  // D-32: disconnect wipes the stored session token; the next
  // connection must fetch a fresh one from the source instead of
  // reusing bytes kept in plain memory.
  struct counting_source final : token_source {
    int fetches = 0;
    qcore::result<session_token> next_token() override {
      ++fetches;
      return qcore::result<session_token>::ok(
          deterministic_token_source::default_token());
    }
  };
  auto host_source = std::make_shared<counting_source>();
  auto worker_source = std::make_shared<counting_source>();
  auto make = [](role peer, const std::shared_ptr<counting_source>& source) {
    auto ep = std::make_unique<endpoint>();
    ep->authorizer = std::make_shared<default_authorizer>();
    endpoint* raw = ep.get();
    channel_options options;
    options.peer_role = peer;
    auto created = channel::create(
        options, ep->clock, source, ep->authorizer, &ep->router_,
        [raw](std::uint64_t id, qcore::result<envelope> outcome) {
          raw->responses.emplace(id, std::move(outcome));
        });
    EXPECT_TRUE(created.has_value()) << created.error().to_string();
    ep->chan = std::move(created).take_value();
    return ep;
  };
  auto host = make(role::worker, host_source);
  auto worker = make(role::host, worker_source);
  auto connect_pair = [&] {
    ASSERT_TRUE(host->chan->on_transport_connected().has_value());
    ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
    ASSERT_TRUE(host->chan->begin_handshake().has_value());
    ASSERT_TRUE(worker->chan->begin_handshake().has_value());
    pump(*host, *worker);
  };
  connect_pair();
  ASSERT_EQ(host->chan->state(), channel_state::connected);
  const int fetches_first = host_source->fetches;
  EXPECT_GE(fetches_first, 1);
  // D-32 proof seam: the token is engaged while connected...
  EXPECT_TRUE(host->chan->test_session_token_engaged());
  EXPECT_TRUE(worker->chan->test_session_token_engaged());

  host->chan->on_transport_disconnected();
  worker->chan->on_transport_disconnected();
  // ...and disengaged after disconnect. With the wipe removed the
  // member stays engaged and this fails — the pre-seam test could
  // not observe that.
  EXPECT_FALSE(host->chan->test_session_token_engaged());
  EXPECT_FALSE(worker->chan->test_session_token_engaged());
  host->clock->advance(std::chrono::milliseconds{1000});
  worker->clock->advance(std::chrono::milliseconds{1000});
  host->chan->tick();
  worker->chan->tick();
  connect_pair();
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_GT(host_source->fetches, fetches_first);
}

TEST(ChannelReconnect, TokenRotatedOnReconnect) {
  struct rotating_source final : token_source {
    session_token current{};
    qcore::result<session_token> next_token() override {
      return qcore::result<session_token>::ok(current);
    }
  };
  auto host_source = std::make_shared<rotating_source>();
  auto worker_source = std::make_shared<rotating_source>();
  host_source->current = deterministic_token_source::default_token();
  worker_source->current = deterministic_token_source::default_token();
  auto make = [](role peer, const std::shared_ptr<rotating_source>& source) {
    auto ep = std::make_unique<endpoint>();
    ep->authorizer = std::make_shared<default_authorizer>();
    endpoint* raw = ep.get();
    channel_options options;
    options.peer_role = peer;
    auto created = channel::create(
        options, ep->clock, source, ep->authorizer, &ep->router_,
        [raw](std::uint64_t id, qcore::result<envelope> outcome) {
          raw->responses.emplace(id, std::move(outcome));
        });
    EXPECT_TRUE(created.has_value()) << created.error().to_string();
    ep->chan = std::move(created).take_value();
    return ep;
  };
  auto host = make(role::worker, host_source);
  auto worker = make(role::host, worker_source);
  auto connect_pair = [&] {
    ASSERT_TRUE(host->chan->on_transport_connected().has_value());
    ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
    ASSERT_TRUE(host->chan->begin_handshake().has_value());
    ASSERT_TRUE(worker->chan->begin_handshake().has_value());
    pump(*host, *worker);
  };
  connect_pair();
  ASSERT_EQ(host->chan->state(), channel_state::connected);

  // Phase 1: both rotate to B -> reconnect succeeds with B.
  host->chan->on_transport_disconnected();
  worker->chan->on_transport_disconnected();
  session_token token_b{};
  token_b.fill(0xAB);
  host_source->current = token_b;
  worker_source->current = token_b;
  host->clock->advance(std::chrono::milliseconds{1000});
  worker->clock->advance(std::chrono::milliseconds{1000});
  host->chan->tick();
  worker->chan->tick();
  connect_pair();
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_EQ(worker->chan->state(), channel_state::connected);

  // Phase 2: only the host rotates to C -> handshake must fail.
  host->chan->on_transport_disconnected();
  worker->chan->on_transport_disconnected();
  session_token token_c{};
  token_c.fill(0xCD);
  host_source->current = token_c;
  host->clock->advance(std::chrono::milliseconds{1000});
  worker->clock->advance(std::chrono::milliseconds{1000});
  host->chan->tick();
  worker->chan->tick();
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  // Manual exchange: the mismatched handshake legitimately errors.
  for (int i = 0; i < 4; ++i) {
    if (host->chan->has_outbound()) {
      const auto bytes = host->chan->take_outbound();
      static_cast<void>(
          worker->chan->on_bytes_received(bytes.data(), bytes.size()));
    }
    if (worker->chan->has_outbound()) {
      const auto bytes = worker->chan->take_outbound();
      static_cast<void>(
          host->chan->on_bytes_received(bytes.data(), bytes.size()));
    }
  }
  EXPECT_NE(host->chan->state(), channel_state::connected);
  EXPECT_NE(worker->chan->state(), channel_state::connected);
}

// IPC-12 (reentrancy): a response callback that closes the channel
// (and sends a request) reentrantly, mid-batch, must not
// double-fire callbacks, crash, or process further envelopes into
// the closed channel.
TEST(ChannelReentrancy, CallbackReentrancySafe) {
  auto worker = make_endpoint(role::host);
  ASSERT_TRUE(worker->router_.register_handler(
                  "demo.echo",
                  [](const std::vector<std::uint8_t>& payload) {
                    return qcore::result<std::vector<std::uint8_t>>::ok(
                        payload);
                  })
                  .has_value());

  // Host endpoint whose response callback closes the channel on the
  // first response and tries to send another request reentrantly.
  struct host_side {
    std::shared_ptr<manual_clock> clock = std::make_shared<manual_clock>();
    std::shared_ptr<deterministic_token_source> tokens =
        std::make_shared<deterministic_token_source>();
    std::shared_ptr<default_authorizer> authorizer =
        std::make_shared<default_authorizer>();
    router router_;
    std::map<std::uint64_t, qcore::result<envelope>> responses;
    int callback_count = 0;
    std::unique_ptr<channel> chan;
  };
  host_side host;
  channel_options options;
  options.peer_role = role::worker;
  auto created = channel::create(
      options, host.clock, host.tokens, host.authorizer, &host.router_,
      [&host](std::uint64_t id, qcore::result<envelope> outcome) {
        ++host.callback_count;
        host.responses.emplace(id, std::move(outcome));
        if (host.callback_count == 1) {
          // Reentrant calls from inside the callback.
          static_cast<void>(host.chan->send_request("demo.echo", {7}));
          host.chan->close();
        }
      });
  ASSERT_TRUE(created.has_value()) << created.error().to_string();
  host.chan = std::move(created).take_value();

  ASSERT_TRUE(host.chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host.chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  // Pump handshake bytes manually (pump() takes endpoints).
  for (int i = 0; i < 10; ++i) {
    bool moved = false;
    if (host.chan->has_outbound()) {
      const auto bytes = host.chan->take_outbound();
      ASSERT_TRUE(worker->chan->on_bytes_received(bytes.data(), bytes.size())
                      .has_value());
      moved = true;
    }
    if (worker->chan->has_outbound()) {
      const auto bytes = worker->chan->take_outbound();
      ASSERT_TRUE(host.chan->on_bytes_received(bytes.data(), bytes.size())
                      .has_value());
      moved = true;
    }
    if (!moved) {
      break;
    }
  }
  ASSERT_EQ(host.chan->state(), channel_state::connected);

  const auto first = host.chan->send_request("demo.echo", {1});
  const auto second = host.chan->send_request("demo.echo", {2});
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  // Deliver both requests to the worker; both replies come back in
  // ONE batch. The first reply's callback closes the channel; the
  // second reply must not be processed into the closed channel,
  // and each pending fires exactly once (first: ok; second: failed
  // by close()).
  {
    const auto bytes = host.chan->take_outbound();
    ASSERT_TRUE(worker->chan->on_bytes_received(bytes.data(), bytes.size())
                    .has_value());
  }
  {
    const auto bytes = worker->chan->take_outbound();
    ASSERT_TRUE(host.chan->on_bytes_received(bytes.data(), bytes.size())
                    .has_value());
  }
  EXPECT_EQ(host.chan->state(), channel_state::closed);
  // Exactly-once per pending: first ok; second and the reentrantly
  // sent third failed by close(). No callback fires twice.
  EXPECT_EQ(host.responses.size(), 3U);
  EXPECT_EQ(host.callback_count, 3);
  ASSERT_TRUE(host.responses.count(first.value()) == 1U);
  EXPECT_TRUE(host.responses.at(first.value()).has_value());
  ASSERT_TRUE(host.responses.count(second.value()) == 1U);
  EXPECT_FALSE(host.responses.at(second.value()).has_value());
}

TEST(ChannelEvent, UnauthorizedEventRejected) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  ASSERT_TRUE(host->router_.subscribe(
      "worker.event",
      [&host](const envelope& event) { host->events.push_back(event); })
                  .has_value());
  connect_pair(*host, *worker);
  // The host's authorizer lists no worker events (make_host allows
  // only the "host.echo" request), so this event is unauthorized.
  ASSERT_TRUE(worker->chan->send_event("worker.event", BytesOf("boom"))
                  .has_value());
  pump(*host, *worker);
  EXPECT_TRUE(host->events.empty());
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  // The channel is still usable: an authorized request round-trips.
  ASSERT_TRUE(host->router_.register_handler(
      "host.echo",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      }).has_value());
  const auto sent = worker->chan->send_request("host.echo", BytesOf("hi"));
  ASSERT_TRUE(sent.has_value());
  pump(*host, *worker);
  const auto found = worker->responses.find(sent.value());
  ASSERT_TRUE(found != worker->responses.end());
  EXPECT_TRUE(found->second.has_value());
}

// IPC-01 counterpart: a worker event whose type IS on the host's
// worker event allowlist is delivered normally.
TEST(ChannelEvent, AuthorizedWorkerEventDelivered) {
  auto host = make_endpoint(role::worker, {"host.echo"}, {"worker.event"});
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  ASSERT_TRUE(host->router_.subscribe(
      "worker.event",
      [&host](const envelope& event) { host->events.push_back(event); })
                  .has_value());
  connect_pair(*host, *worker);
  ASSERT_TRUE(worker->chan->send_event("worker.event", BytesOf("ping"))
                  .has_value());
  pump(*host, *worker);
  ASSERT_EQ(host->events.size(), 1U);
  EXPECT_EQ(host->events[0].type, "worker.event");
  EXPECT_EQ(StringOf(host->events[0].payload), "ping");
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
  // 4 attempts, not 5: the budget is exhausted via
  // consecutive_failures_ — the triggering fast disconnect is failure
  // 1, so the 4th failed attempt reaches 5 — and the 5th
  // on_reconnect_failed() is a no-op on the already-closed channel.
  // The budget counts 5 consecutive failures of ANY kind (a fast
  // disconnect plus failed attempts), not 5 attempts alone.
  EXPECT_EQ(worker->chan->reconnect_attempts(), 4U);
  EXPECT_EQ(worker->chan->consecutive_failures(), 5U);
  // A closed channel stays closed: no further reconnects.
  worker->clock->advance(std::chrono::milliseconds{60000});
  worker->chan->tick();
  EXPECT_EQ(worker->chan->state(), channel_state::closed);
  EXPECT_FALSE(worker->chan->reconnect_due());
}

TEST(ChannelReconnect, PartialFrameDoesNotCorruptReconnect) {
  // (e): a partial frame fed before a disconnect must not corrupt the
  // next connection — the decoder is reset on disconnect (and on
  // connect). Without the reset, the stale bytes would corrupt the
  // new handshake's length prefix and kill the channel.
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  register_worker_echo(*worker);
  connect_pair(*host, *worker);
  // Feed the first 3 bytes of a request frame into the host's decoder
  // (a partial length prefix — no complete frame yet).
  envelope request;
  request.kind = message_kind::request;
  request.flags = 0;
  request.correlation_id = 42;
  request.type = "worker.echo";
  request.payload = BytesOf("stale");
  const auto framed = encode_frame(request);
  ASSERT_TRUE(framed.has_value());
  const std::vector<std::uint8_t>& wire = framed.value();
  ASSERT_GE(wire.size(), 3U);
  const auto fed = host->chan->on_bytes_received(wire.data(), 3);
  ASSERT_TRUE(fed.has_value()) << fed.error().to_string();
  // Disconnect both sides, then reconnect and re-handshake.
  host->chan->on_transport_disconnected();
  worker->chan->on_transport_disconnected();
  ASSERT_EQ(host->chan->state(), channel_state::reconnecting);
  ASSERT_EQ(worker->chan->state(), channel_state::reconnecting);
  ASSERT_TRUE(host->chan->on_transport_connected().has_value());
  ASSERT_TRUE(worker->chan->on_transport_connected().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(worker->chan->begin_handshake().has_value());
  pump(*host, *worker);
  ASSERT_EQ(host->chan->state(), channel_state::connected);
  ASSERT_EQ(worker->chan->state(), channel_state::connected);
  // The new connection is healthy: an echo round-trips.
  const auto sent = host->chan->send_request("worker.echo", BytesOf("hi"));
  ASSERT_TRUE(sent.has_value());
  pump(*host, *worker);
  const auto found = host->responses.find(sent.value());
  ASSERT_TRUE(found != host->responses.end());
  ASSERT_TRUE(found->second.has_value());
  EXPECT_EQ(StringOf(found->second.value().payload), "hi");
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

TEST(ChannelLimits, PendingCapValidationRejectsBadValues) {
  channel_options options;
  options.limits.max_pending_requests = 0;
  const auto zero = validate_channel_options(options);
  ASSERT_FALSE(zero.has_value());
  EXPECT_EQ(zero.error().code, qcore::errors::kInvalidArgument);
  options.limits.max_pending_requests = kHardMaxPendingRequests + 1;
  const auto over = validate_channel_options(options);
  ASSERT_FALSE(over.has_value());
  EXPECT_EQ(over.error().code, qcore::errors::kInvalidArgument);
  options.limits.max_pending_requests = kHardMaxPendingRequests;
  EXPECT_TRUE(validate_channel_options(options).has_value());
  options.limits.max_pending_requests = kDefaultMaxPendingRequests;
  options.limits.max_outbound_bytes = 0;
  const auto zero_out = validate_channel_options(options);
  ASSERT_FALSE(zero_out.has_value());
  EXPECT_EQ(zero_out.error().code, qcore::errors::kInvalidArgument);
  options.limits.max_outbound_bytes = kHardMaxOutboundBytes + 1;
  const auto over_out = validate_channel_options(options);
  ASSERT_FALSE(over_out.has_value());
  EXPECT_EQ(over_out.error().code, qcore::errors::kInvalidArgument);
  options.limits.max_outbound_bytes = kHardMaxOutboundBytes;
  EXPECT_TRUE(validate_channel_options(options).has_value());
}

TEST(ChannelLimits, PendingCapEnforcedAtRuntime) {
  channel_options options;
  options.limits.max_pending_requests = 2;
  auto host = make_endpoint_with_options(role::worker, {"host.echo"},
                                         options);
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  ASSERT_TRUE(host->chan->send_request("worker.echo", {}).has_value());
  ASSERT_TRUE(host->chan->send_request("worker.echo", {}).has_value());
  EXPECT_EQ(host->chan->pending_count(), 2U);
  const auto third = host->chan->send_request("worker.echo", {});
  ASSERT_FALSE(third.has_value());
  EXPECT_EQ(third.error().code, errors::kIpcTooManyPending);
  EXPECT_EQ(host->chan->pending_count(), 2U);
  // Cancelling one frees the slot: the next send succeeds.
  ASSERT_TRUE(host->chan->cancel_request(1).has_value());
  EXPECT_EQ(host->chan->pending_count(), 1U);
  ASSERT_TRUE(host->chan->send_request("worker.echo", {}).has_value());
  EXPECT_EQ(host->chan->pending_count(), 2U);
}

TEST(ChannelLimits, OutboundCapEnforced) {
  // 128 bytes fits the 71-byte handshake frame but not a 137-byte
  // echo request (4 + 22 + 11 + 100).
  channel_options options;
  options.limits.max_outbound_bytes = 128;
  auto host = make_endpoint_with_options(role::worker, {"host.echo"},
                                         options);
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  EXPECT_EQ(host->chan->outbound_bytes(), 0U);
  const std::vector<std::uint8_t> big(100, 0x41);
  const auto oversize = host->chan->send_request("worker.echo", big);
  ASSERT_FALSE(oversize.has_value());
  EXPECT_EQ(oversize.error().code, errors::kIpcOutboundFull);
  EXPECT_EQ(host->chan->pending_count(), 0U);
  EXPECT_EQ(host->chan->outbound_bytes(), 0U);
  // A small request (38 bytes) still fits and registers.
  ASSERT_TRUE(host->chan->send_request("worker.echo", BytesOf("x"))
                  .has_value());
  EXPECT_EQ(host->chan->pending_count(), 1U);
  EXPECT_EQ(host->chan->outbound_bytes(), 38U);
}

TEST(ChannelCancel, CancelsPendingWithExactlyOnce) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  register_worker_echo(*worker);
  connect_pair(*host, *worker);
  const auto sent = host->chan->send_request("worker.echo", BytesOf("hi"));
  ASSERT_TRUE(sent.has_value());
  const std::uint64_t id = sent.value();
  // Deliver the request to the worker (it dispatches the echo) but
  // hold the response back on the worker side.
  pump_one_way(*host, *worker);
  EXPECT_TRUE(host->responses.empty());
  ASSERT_TRUE(host->chan->cancel_request(id).has_value());
  EXPECT_EQ(host->chan->pending_count(), 0U);
  const auto found = host->responses.find(id);
  ASSERT_TRUE(found != host->responses.end());
  const qcore::result<envelope>& outcome = found->second;
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code, errors::kIpcCancelled);
  // A second cancel of the same id is rejected: the callback must
  // never fire twice for one request.
  const auto again = host->chan->cancel_request(id);
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error().code, qcore::errors::kNotFound);
  // The late echo response arrives now: it is dropped (unknown id)
  // and the channel stays up with exactly one recorded outcome.
  pump_one_way(*worker, *host);
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_EQ(host->responses.size(), 1U);
}

TEST(ChannelCancel, UnknownIdRejected) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  const auto missing = host->chan->cancel_request(999);
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::errors::kNotFound);
}

// Drives a bare channel (created with channel::create, no endpoint
// helper) to connected by feeding it a peer handshake carrying the
// deterministic default token.
void drive_to_connected(channel& chan, const ipc_options& limits) {
  ASSERT_TRUE(chan.on_transport_connected().has_value());
  ASSERT_TRUE(chan.begin_handshake().has_value());
  const session_token token = deterministic_token_source::default_token();
  envelope peer_handshake;
  peer_handshake.kind = message_kind::handshake;
  peer_handshake.type = std::string(kHandshakeType);
  peer_handshake.payload.assign(token.begin(), token.end());
  const auto framed = encode_frame(peer_handshake, limits);
  ASSERT_TRUE(framed.has_value()) << framed.error().to_string();
  const auto fed =
      chan.on_bytes_received(framed.value().data(), framed.value().size());
  ASSERT_TRUE(fed.has_value()) << fed.error().to_string();
  ASSERT_EQ(chan.state(), channel_state::connected);
}

// Creates a bare channel (no endpoint) on the given manual clock and
// drives it to connected. The shared clock lets flapping tests
// advance time deterministically.
std::unique_ptr<channel> make_connected_channel(
    const std::shared_ptr<manual_clock>& clock, channel_options options) {
  auto created = channel::create(
      options, clock, std::make_shared<deterministic_token_source>(),
      std::make_shared<default_authorizer>(), nullptr,
      [](std::uint64_t /*id*/,
         const qcore::result<envelope>& /*outcome*/) {});
  EXPECT_TRUE(created.has_value()) << created.error().to_string();
  if (!created.has_value()) {
    return nullptr;
  }
  auto chan = std::move(created).take_value();
  drive_to_connected(*chan, options.limits);
  return chan;
}

TEST(ChannelReconnect, RapidFlapExhaustsBudget) {
  // Flapping protection (Step 2 fix batch): a peer that connects,
  // handshakes and immediately disconnects in a loop must exhaust
  // the reconnect budget and close the channel — the counters are no
  // longer zeroed on handshake completion. Each fast disconnect
  // consumes one failure; the 5th exhausts the budget (max 5).
  auto clock = std::make_shared<manual_clock>();
  channel_options options;
  auto chan = make_connected_channel(clock, options);
  ASSERT_NE(chan, nullptr);
  ASSERT_EQ(chan->state(), channel_state::connected);
  for (int cycle = 0; cycle < 5; ++cycle) {
    chan->on_transport_disconnected();
    if (chan->state() == channel_state::closed) {
      break;
    }
    ASSERT_EQ(chan->state(), channel_state::reconnecting);
    drive_to_connected(*chan, options.limits);
  }
  EXPECT_EQ(chan->state(), channel_state::closed);
  EXPECT_EQ(chan->reconnect_attempts(), 0U);
  EXPECT_EQ(chan->consecutive_failures(), 5U);
}

TEST(ChannelReconnect, StableConnectionResetsBudget) {
  // The other half of the flapping protection: a connection that
  // survives past the stability period (5000 ms default) resets the
  // counters and gets a fresh budget.
  auto clock = std::make_shared<manual_clock>();
  channel_options options;
  auto chan = make_connected_channel(clock, options);
  ASSERT_NE(chan, nullptr);
  // Burn some budget with two fast flaps (failures 2).
  for (int cycle = 0; cycle < 2; ++cycle) {
    chan->on_transport_disconnected();
    ASSERT_EQ(chan->state(), channel_state::reconnecting);
    drive_to_connected(*chan, options.limits);
  }
  EXPECT_EQ(chan->consecutive_failures(), 2U);
  // Let the connection survive past the stability period, then
  // disconnect: the disconnect is stable, so both counters reset.
  clock->advance(std::chrono::milliseconds{6000});
  chan->on_transport_disconnected();
  ASSERT_EQ(chan->state(), channel_state::reconnecting);
  EXPECT_EQ(chan->reconnect_attempts(), 0U);
  EXPECT_EQ(chan->consecutive_failures(), 0U);
  // The fresh budget really is fresh: 4 more fast flaps leave the
  // channel reconnecting (failures 4 < 5); only the 5th closes it.
  for (int cycle = 0; cycle < 4; ++cycle) {
    drive_to_connected(*chan, options.limits);
    chan->on_transport_disconnected();
    ASSERT_EQ(chan->state(), channel_state::reconnecting);
  }
  EXPECT_EQ(chan->consecutive_failures(), 4U);
  drive_to_connected(*chan, options.limits);
  chan->on_transport_disconnected();
  EXPECT_EQ(chan->state(), channel_state::closed);
  EXPECT_EQ(chan->consecutive_failures(), 5U);
}

TEST(ChannelIds, NextFreeIdSkipsBusyId) {
  // The probe behind channel::next_free_id()
  // (detail::next_free_id_from): a busy id is skipped and the next
  // free id is returned. The public API cannot reach this branch (ids
  // are channel-generated, monotonic from 1 — a busy id is only
  // reachable on u64 wraparound), so the probe is tested in isolation
  // through its seam.
  const auto occupied_567 = [](std::uint64_t id) {
    return id == 5 || id == 6 || id == 7;
  };
  EXPECT_EQ(detail::next_free_id_from(5, occupied_567, 10), 8U);
  EXPECT_EQ(detail::next_free_id_from(
                5, [](std::uint64_t id) { return id == 5; }, 10),
            6U);
  // Wraparound: UINT64_MAX is busy, so the probe wraps to 1.
  EXPECT_EQ(detail::next_free_id_from(
                UINT64_MAX, [](std::uint64_t id) { return id == UINT64_MAX; },
                10),
            1U);
  // Start 0 is reserved: the probe starts at 1.
  EXPECT_EQ(detail::next_free_id_from(
                0, [](std::uint64_t /*id*/) { return false; }, 10),
            1U);
  // No free id within the probe budget: 0 (the caller fails closed).
  EXPECT_EQ(detail::next_free_id_from(
                5, [](std::uint64_t /*id*/) { return true; }, 3),
            0U);
}

TEST(ChannelIds, SendRequestSkipsBusyId) {
  // Real send_request proof (Step 2 second fix batch): with id 2
  // already pending, a send_request that would otherwise take 2 takes
  // 3 and succeeds — next_free_id() skips the busy id. The counter is
  // positioned with the test-only seam set_next_id_for_test(): through
  // the public API the counter is monotonic, so without the seam this
  // branch is only reachable on u64 wraparound.
  auto clock = std::make_shared<manual_clock>();
  channel_options options;
  auto chan = make_connected_channel(clock, options);
  ASSERT_NE(chan, nullptr);
  const auto first = chan->send_request("worker.echo", BytesOf("a"));
  ASSERT_TRUE(first.has_value()) << first.error().to_string();
  const std::uint64_t first_id = first.value();
  EXPECT_EQ(first_id, 1U);
  const auto second = chan->send_request("worker.echo", BytesOf("b"));
  ASSERT_TRUE(second.has_value()) << second.error().to_string();
  const std::uint64_t second_id = second.value();
  EXPECT_EQ(second_id, 2U);
  EXPECT_EQ(chan->pending_count(), 2U);
  // Position the counter back onto the busy id 2.
  chan->set_next_id_for_test(2);
  EXPECT_EQ(chan->next_correlation_id(), 2U);
  const auto third = chan->send_request("worker.echo", BytesOf("c"));
  ASSERT_TRUE(third.has_value()) << third.error().to_string();
  const std::uint64_t third_id = third.value();
  EXPECT_EQ(third_id, 3U);
  EXPECT_EQ(chan->pending_count(), 3U);
  EXPECT_EQ(chan->next_correlation_id(), 4U);
}

TEST(ChannelLimits, HandshakeAndRequestCountTogetherAgainstOutboundCap) {
  // Ceiling audit (Step 2 fix batch): the handshake frame and the
  // request frame are BOTH counted against the outbound cap — the
  // handshake bytes are not free. Handshake = 71 bytes, a 1-byte
  // "worker.echo" request = 38 bytes, 109 together.
  auto clock = std::make_shared<manual_clock>();
  channel_options options;
  options.limits.max_outbound_bytes = 100;
  auto chan = make_connected_channel(clock, options);
  ASSERT_NE(chan, nullptr);
  // The handshake frame (71 bytes) is still queued — drive_to_connected
  // feeds the peer handshake in but never pumps ours out.
  EXPECT_EQ(chan->outbound_bytes(), 71U);
  const auto over = chan->send_request("worker.echo", BytesOf("x"));
  ASSERT_FALSE(over.has_value());
  EXPECT_EQ(over.error().code, errors::kIpcOutboundFull);
  EXPECT_EQ(chan->pending_count(), 0U);
  // With a cap of 110 the same two frames fit together (71 + 38 = 109).
  channel_options wide_options;
  wide_options.limits.max_outbound_bytes = 110;
  auto wide = make_connected_channel(clock, wide_options);
  ASSERT_NE(wide, nullptr);
  EXPECT_EQ(wide->outbound_bytes(), 71U);
  const auto ok = wide->send_request("worker.echo", BytesOf("x"));
  ASSERT_TRUE(ok.has_value()) << ok.error().to_string();
  EXPECT_EQ(wide->pending_count(), 1U);
  EXPECT_EQ(wide->outbound_bytes(), 109U);
}

TEST(ChannelClose, DestroyingChannelDropsPendingSilently) {
  // Regression (ASan heap-use-after-free, Step 2): destroying a
  // channel with pending requests must NOT invoke the response
  // callback — the callback may touch state its owner already
  // destroyed (an endpoint that destroys its response map before the
  // channel). Call close() explicitly to receive the notifications
  // (see ExplicitCloseDeliversPendingFailures).
  int callbacks = 0;
  channel_options options;
  auto created = channel::create(
      options, std::make_shared<manual_clock>(),
      std::make_shared<deterministic_token_source>(),
      std::make_shared<default_authorizer>(), nullptr,
      [&callbacks](std::uint64_t /*id*/,
                   const qcore::result<envelope>& /*outcome*/) {
        ++callbacks;
      });
  ASSERT_TRUE(created.has_value()) << created.error().to_string();
  auto chan = std::move(created).take_value();
  drive_to_connected(*chan, options.limits);
  const auto sent = chan->send_request("worker.echo", {});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  EXPECT_EQ(chan->pending_count(), 1U);
  EXPECT_EQ(callbacks, 0);
  // Destroy the channel with the request still pending: no callback.
  chan.reset();
  EXPECT_EQ(callbacks, 0);
}

TEST(ChannelClose, ExplicitCloseDeliversPendingFailures) {
  // The positive control for the test above: an explicit close() DOES
  // deliver the failure notification for a pending request, exactly
  // once, with kIpcNotConnected.
  int callbacks = 0;
  int last_error_code = 0;
  channel_options options;
  auto created = channel::create(
      options, std::make_shared<manual_clock>(),
      std::make_shared<deterministic_token_source>(),
      std::make_shared<default_authorizer>(), nullptr,
      [&callbacks, &last_error_code](
          std::uint64_t /*id*/,
          const qcore::result<envelope>& outcome) {
        ++callbacks;
        if (!outcome.has_value()) {
          last_error_code = outcome.error().code;
        }
      });
  ASSERT_TRUE(created.has_value()) << created.error().to_string();
  auto chan = std::move(created).take_value();
  drive_to_connected(*chan, options.limits);
  const auto sent = chan->send_request("worker.echo", {});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  EXPECT_EQ(chan->pending_count(), 1U);
  chan->close();
  EXPECT_EQ(callbacks, 1);
  EXPECT_EQ(last_error_code, errors::kIpcNotConnected);
  EXPECT_EQ(chan->pending_count(), 0U);
  EXPECT_EQ(chan->state(), channel_state::closed);
}

TEST(ChannelIds, UniqueAcrossPendingTable) {
  channel_options options;
  options.limits.max_pending_requests = 256;
  auto host = make_endpoint_with_options(role::worker, {"host.echo"},
                                         options);
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  connect_pair(*host, *worker);
  std::set<std::uint64_t> ids;
  std::uint64_t previous = 0;
  for (int i = 0; i < 200; ++i) {
    const auto sent = host->chan->send_request("worker.echo", {});
    ASSERT_TRUE(sent.has_value()) << "request " << i;
    const std::uint64_t id = sent.value();
    // Monotonic and never seen before: the table never holds two
    // entries with the same id (next_free_id() skips occupied ids;
    // only reachable on u64 wraparound).
    EXPECT_GT(id, previous);
    EXPECT_TRUE(ids.insert(id).second) << "duplicate id " << id;
    previous = id;
  }
  EXPECT_EQ(ids.size(), 200U);
  EXPECT_EQ(host->chan->pending_count(), 200U);
}

}  // namespace

// D-12: one oversized handler result must not close the channel
// for every caller. The caller gets a handler_failed error
// response, the channel stays connected, and a following request
// succeeds.
TEST(ChannelRequest, OversizeResponseBecomesErrorResponse) {
  auto host = make_host();
  auto worker = make_worker();
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  register_worker_echo(*worker);
  ASSERT_TRUE(worker->router_.register_handler(
      "worker.big",
      [](const std::vector<std::uint8_t>&) {
        return qcore::result<std::vector<std::uint8_t>>::ok(
            std::vector<std::uint8_t>(
                static_cast<std::size_t>(2) * 1024 * 1024, 0xCD));
      }).has_value());
  connect_pair(*host, *worker);

  const auto sent = host->chan->send_request("worker.big", BytesOf("x"));
  ASSERT_TRUE(sent.has_value());
  const std::uint64_t id = sent.value();
  pump(*host, *worker);

  const auto found = host->responses.find(id);
  ASSERT_TRUE(found != host->responses.end());
  ASSERT_FALSE(found->second.has_value());
  EXPECT_EQ(found->second.error().code, errors::kIpcHandlerFailed);
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_EQ(worker->chan->state(), channel_state::connected);

  const auto echo = host->chan->send_request("worker.echo", BytesOf("hi"));
  ASSERT_TRUE(echo.has_value());
  pump(*host, *worker);
  const auto echo_found = host->responses.find(echo.value());
  ASSERT_TRUE(echo_found != host->responses.end());
  ASSERT_TRUE(echo_found->second.has_value());
  EXPECT_EQ(echo_found->second.value().payload, BytesOf("hi"));
}

// D-12, full-queue shape: a response that does not fit the
// outbound queue becomes an outbound_full error response; the
// channel stays connected and a following small request succeeds.
TEST(ChannelRequest, FullOutboundQueueBecomesErrorResponse) {
  auto host = make_host();
  channel_options worker_options;
  worker_options.limits.max_outbound_bytes = 100;
  auto worker = make_endpoint_with_options(role::host, {}, worker_options);
  ASSERT_NE(host, nullptr);
  ASSERT_NE(worker, nullptr);
  register_worker_echo(*worker);
  connect_pair(*host, *worker);

  const std::vector<std::uint8_t> payload(200, 0x41);
  const auto sent = host->chan->send_request("worker.echo", payload);
  ASSERT_TRUE(sent.has_value());
  const std::uint64_t id = sent.value();
  pump(*host, *worker);

  const auto found = host->responses.find(id);
  ASSERT_TRUE(found != host->responses.end());
  ASSERT_FALSE(found->second.has_value());
  EXPECT_EQ(found->second.error().code, errors::kIpcOutboundFull);
  EXPECT_EQ(host->chan->state(), channel_state::connected);
  EXPECT_EQ(worker->chan->state(), channel_state::connected);

  const auto echo = host->chan->send_request("worker.echo", BytesOf("hi"));
  ASSERT_TRUE(echo.has_value());
  pump(*host, *worker);
  const auto echo_found = host->responses.find(echo.value());
  ASSERT_TRUE(echo_found != host->responses.end());
  ASSERT_TRUE(echo_found->second.has_value());
  EXPECT_EQ(echo_found->second.value().payload, BytesOf("hi"));
}
