// Portable tests for app.get_state (UI-to-engine contract, APP-1).
//
// The payload builder is pure, so the shape is pinned here on every platform.
// The dispatch test drives a real qcore::host::bridge with the same
// registration main.cpp uses (type + validate_empty_payload + the payload
// builder), which proves the envelope, the type allowlist, the step-6
// payload check and the reply shape without a window, a WebView2 or a host.
#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

#include "app_state.hpp"
#include "qcore/host/bridge.hpp"
#include "qcore/json/json.hpp"

namespace {

using qassimz::host_app::app_state_payload;
using qassimz::host_app::app_state_snapshot;
using qassimz::host_app::join_storage_notes;
using qassimz::host_app::kAppGetStateRequestType;
using qcore::host::bridge;
using qcore::host::json_value;

// The value at `path` one level below `parent`, or null. The tests fail with a
// named message instead of aborting on a missing field (as_object() and
// as_string() abort on the wrong kind).
const json_value* child(const json_value& parent, const std::string& key) {
  if (!parent.is_object()) {
    return nullptr;
  }
  return parent.find(key);
}

// The object's member names in serialization order.
std::vector<std::string> member_names(const json_value& object) {
  std::vector<std::string> names;
  if (!object.is_object()) {
    return names;
  }
  for (const auto& member : object.as_object()) {
    names.push_back(member.first);
  }
  return names;
}

// Parses a bridge response body; the caller asserts on the value.
json_value parse_or_null(const std::string& text) {
  const auto parsed = qcore::host::parse_json(text);
  if (!parsed.has_value()) {
    return json_value{};
  }
  return parsed.value();
}

}  // namespace

// The documented shape with nothing open: the contract's five top-level
// fields, the storage and worker sub-objects, and project_open false.
TEST(AppState, PayloadHasTheContractShape) {
  const app_state_snapshot snapshot;
  const json_value payload = app_state_payload(snapshot);
  ASSERT_TRUE(payload.is_object());

  EXPECT_EQ(member_names(payload),
            (std::vector<std::string>{"contract_version", "lifecycle",
                                      "storage", "worker", "project_open"}));

  const json_value* version = child(payload, "contract_version");
  ASSERT_NE(version, nullptr);
  ASSERT_TRUE(version->is_integer());
  EXPECT_EQ(version->as_integer().value_or(0), 1);

  // No host to ask yet: the named absence, not one of the six states.
  const json_value* lifecycle = child(payload, "lifecycle");
  ASSERT_NE(lifecycle, nullptr);
  ASSERT_TRUE(lifecycle->is_string());
  EXPECT_EQ(lifecycle->as_string(), "unknown");

  const json_value* storage = child(payload, "storage");
  ASSERT_NE(storage, nullptr);
  ASSERT_TRUE(storage->is_object());
  EXPECT_EQ(member_names(*storage),
            (std::vector<std::string>{"enabled", "degraded", "notes"}));
  const json_value* storage_enabled = child(*storage, "enabled");
  const json_value* storage_degraded = child(*storage, "degraded");
  const json_value* storage_notes = child(*storage, "notes");
  ASSERT_NE(storage_enabled, nullptr);
  ASSERT_NE(storage_degraded, nullptr);
  ASSERT_NE(storage_notes, nullptr);
  ASSERT_TRUE(storage_enabled->is_boolean());
  ASSERT_TRUE(storage_degraded->is_boolean());
  ASSERT_TRUE(storage_notes->is_string());
  EXPECT_FALSE(storage_enabled->as_boolean());
  EXPECT_FALSE(storage_degraded->as_boolean());
  EXPECT_EQ(storage_notes->as_string(), "");

  const json_value* worker = child(payload, "worker");
  ASSERT_NE(worker, nullptr);
  ASSERT_TRUE(worker->is_object());
  EXPECT_EQ(member_names(*worker),
            (std::vector<std::string>{"enabled", "state", "restart_count",
                                      "degraded", "failure_reason",
                                      "last_error", "dropped_log_lines"}));
  const json_value* worker_state = child(*worker, "state");
  const json_value* worker_restarts = child(*worker, "restart_count");
  const json_value* worker_dropped = child(*worker, "dropped_log_lines");
  ASSERT_NE(worker_state, nullptr);
  ASSERT_NE(worker_restarts, nullptr);
  ASSERT_NE(worker_dropped, nullptr);
  ASSERT_TRUE(worker_state->is_string());
  EXPECT_EQ(worker_state->as_string(), "disabled");
  ASSERT_TRUE(worker_restarts->is_integer());
  EXPECT_EQ(worker_restarts->as_unsigned_integer().value_or(99U), 0U);
  ASSERT_TRUE(worker_dropped->is_integer());
  EXPECT_EQ(worker_dropped->as_unsigned_integer().value_or(99U), 0U);

  // APP-1 has no project session, so nothing can be open: false, present, and
  // a boolean - never a missing field and never an error reply.
  const json_value* project_open = child(payload, "project_open");
  ASSERT_NE(project_open, nullptr);
  ASSERT_TRUE(project_open->is_boolean());
  EXPECT_FALSE(project_open->as_boolean());

  // Protocol v1 carries no arrays, and the whole reply must fit the 64 KiB
  // message limit.
  const std::string text = payload.to_string();
  EXPECT_EQ(text.find('['), std::string::npos);
  EXPECT_LT(text.size(), qcore::host::kMaxMessageBytes);
}

// Every field the host exposes reaches the payload unchanged, and the notes
// list becomes one '\n'-separated string.
TEST(AppState, PayloadCarriesTheSnapshotValues) {
  app_state_snapshot snapshot;
  snapshot.lifecycle = "running";
  snapshot.storage_enabled = true;
  snapshot.storage_degraded = true;
  snapshot.storage_notes =
      join_storage_notes({"cache disabled: quota", "settings from backup"});
  snapshot.worker_enabled = true;
  snapshot.worker_state = "failed";
  snapshot.worker_restart_count = 3;
  snapshot.worker_degraded = true;
  snapshot.worker_failure_reason = "worker exited";
  snapshot.worker_last_error = "2020: signature mismatch";
  snapshot.worker_dropped_log_lines = 42;
  snapshot.project_open = false;

  const json_value payload = app_state_payload(snapshot);
  ASSERT_TRUE(payload.is_object());

  const json_value* lifecycle = child(payload, "lifecycle");
  ASSERT_NE(lifecycle, nullptr);
  ASSERT_TRUE(lifecycle->is_string());
  EXPECT_EQ(lifecycle->as_string(), "running");

  const json_value* storage = child(payload, "storage");
  ASSERT_NE(storage, nullptr);
  const json_value* notes = child(*storage, "notes");
  const json_value* storage_degraded = child(*storage, "degraded");
  ASSERT_NE(notes, nullptr);
  ASSERT_NE(storage_degraded, nullptr);
  ASSERT_TRUE(notes->is_string());
  ASSERT_TRUE(storage_degraded->is_boolean());
  EXPECT_EQ(notes->as_string(), "cache disabled: quota\nsettings from backup");
  EXPECT_TRUE(storage_degraded->as_boolean());

  const json_value* worker = child(payload, "worker");
  ASSERT_NE(worker, nullptr);
  const json_value* state = child(*worker, "state");
  const json_value* restarts = child(*worker, "restart_count");
  const json_value* reason = child(*worker, "failure_reason");
  const json_value* last_error = child(*worker, "last_error");
  const json_value* dropped = child(*worker, "dropped_log_lines");
  ASSERT_NE(state, nullptr);
  ASSERT_NE(restarts, nullptr);
  ASSERT_NE(reason, nullptr);
  ASSERT_NE(last_error, nullptr);
  ASSERT_NE(dropped, nullptr);
  ASSERT_TRUE(state->is_string());
  EXPECT_EQ(state->as_string(), "failed");
  ASSERT_TRUE(restarts->is_integer());
  EXPECT_EQ(restarts->as_unsigned_integer().value_or(0U), 3U);
  ASSERT_TRUE(reason->is_string());
  EXPECT_EQ(reason->as_string(), "worker exited");
  ASSERT_TRUE(last_error->is_string());
  EXPECT_EQ(last_error->as_string(), "2020: signature mismatch");
  ASSERT_TRUE(dropped->is_integer());
  EXPECT_EQ(dropped->as_unsigned_integer().value_or(0U), 42U);

  // Joining is what the payload promises: one line per note, no trailing
  // separator, and an empty list stays an empty string.
  EXPECT_EQ(join_storage_notes({}), "");
  EXPECT_EQ(join_storage_notes({"only"}), "only");
}

// The type as the app registers it: a real bridge answers the request with the
// documented shape, a success envelope and the echoed id.
TEST(AppState, RegisteredHandlerAnswersWithTheShape) {
  app_state_snapshot snapshot;
  snapshot.lifecycle = "created";
  snapshot.project_open = false;

  bridge app_bridge;
  const auto registered = app_bridge.register_handler(
      std::string(kAppGetStateRequestType),
      [snapshot](const json_value& /*payload*/) {
        return qcore::result<json_value>::ok(app_state_payload(snapshot));
      },
      qcore::host::validate_empty_payload);
  ASSERT_TRUE(registered.has_value());

  const auto answered = app_bridge.handle_incoming(
      R"({"v":1,"id":"home-1","type":"app.get_state","payload":{}})");
  ASSERT_TRUE(answered.has_value());
  const json_value response = parse_or_null(answered.value());
  ASSERT_TRUE(response.is_object());

  const json_value* id = child(response, "id");
  const json_value* ok = child(response, "ok");
  ASSERT_NE(id, nullptr);
  ASSERT_NE(ok, nullptr);
  ASSERT_TRUE(id->is_string());
  ASSERT_TRUE(ok->is_boolean());
  EXPECT_EQ(id->as_string(), "home-1");
  EXPECT_TRUE(ok->as_boolean());
  EXPECT_EQ(child(response, "error"), nullptr);

  const json_value* result = child(response, "result");
  ASSERT_NE(result, nullptr);
  ASSERT_TRUE(result->is_object());
  const json_value* lifecycle = child(*result, "lifecycle");
  const json_value* project_open = child(*result, "project_open");
  ASSERT_NE(lifecycle, nullptr);
  ASSERT_NE(project_open, nullptr);
  ASSERT_TRUE(lifecycle->is_string());
  EXPECT_EQ(lifecycle->as_string(), "created");
  // False rather than an error: the reply above is ok:true and this field is
  // the contract's own boolean.
  ASSERT_TRUE(project_open->is_boolean());
  EXPECT_FALSE(project_open->as_boolean());
}

// The contract's request payload is {}: anything else is refused at step 6 and
// the handler never runs.
TEST(AppState, NonEmptyPayloadIsRefused) {
  int calls = 0;
  bridge app_bridge;
  const auto registered = app_bridge.register_handler(
      std::string(kAppGetStateRequestType),
      [&calls](const json_value& /*payload*/) {
        ++calls;
        return qcore::result<json_value>::ok(
            app_state_payload(app_state_snapshot{}));
      },
      qcore::host::validate_empty_payload);
  ASSERT_TRUE(registered.has_value());

  const auto answered = app_bridge.handle_incoming(
      R"({"v":1,"id":"home-2","type":"app.get_state","payload":{"cursor":"x"}})");
  ASSERT_TRUE(answered.has_value());
  EXPECT_EQ(calls, 0);

  const json_value response = parse_or_null(answered.value());
  ASSERT_TRUE(response.is_object());
  const json_value* ok = child(response, "ok");
  const json_value* error = child(response, "error");
  ASSERT_NE(ok, nullptr);
  ASSERT_NE(error, nullptr);
  ASSERT_TRUE(ok->is_boolean());
  ASSERT_TRUE(error->is_object());
  EXPECT_FALSE(ok->as_boolean());
  const json_value* code = child(*error, "code");
  ASSERT_NE(code, nullptr);
  ASSERT_TRUE(code->is_string());
  EXPECT_EQ(code->as_string(), "bad_payload");
}
