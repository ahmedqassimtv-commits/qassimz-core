// GTest suite for the qcore::host::webview interface, exercised through a
// fake_webview (Phase 03, Step 2). The real WebView2 adapter lands in
// Step 3; this file proves the interface contract headlessly: callback
// plumbing, call recording, and one-way events.
#include "gtest/gtest.h"

#include <functional>
#include <string>
#include <utility>

#include "qcore/host/bridge.hpp"
#include "qcore/host/recovery.hpp"
#include "qcore/host/security.hpp"
#include "qcore/host/webview.hpp"

namespace {

using qcore::host::bridge;
using qcore::host::json_value;
using qcore::host::process_failure_kind;
using qcore::host::recovery;
using qcore::host::recovery_action;
using qcore::host::security_policy;
using qcore::host::webview;
using qcore::host::webview_bounds;

// A fake WebView2 adapter: every operation succeeds and records that it
// was called; the three set_*_callback methods store the callbacks so
// tests can invoke them as the real adapter would.
class fake_webview : public webview {
 public:
  qcore::host::startup_progress startup_progress_snapshot() const override {
    return qcore::host::startup_progress{};
  }
  void fail_startup_deadline() override {}

  qcore::result<void> create(void* /*parent_window*/) override {
    create_called_ = true;
    return qcore::result<void>::ok();
  }

  qcore::result<void> navigate_home() override {
    navigate_home_called_ = true;
    return qcore::result<void>::ok();
  }

  qcore::result<void> reload() override {
    reload_called_ = true;
    return qcore::result<void>::ok();
  }

  qcore::result<void> post_message(const std::string& json) override {
    post_message_called_ = true;
    last_posted_message_ = json;
    return qcore::result<void>::ok();
  }

  qcore::result<void> close() override {
    close_called_ = true;
    return qcore::result<void>::ok();
  }

  qcore::result<void> resize(webview_bounds bounds) override {
    resize_called_ = true;
    last_resize_x_ = bounds.x;
    last_resize_y_ = bounds.y;
    last_resize_width_ = bounds.width;
    last_resize_height_ = bounds.height;
    return qcore::result<void>::ok();
  }

  qcore::result<void> set_visible(bool visible) override {
    set_visible_called_ = true;
    last_visible_ = visible;
    return qcore::result<void>::ok();
  }

  qcore::result<void> focus() override {
    focus_called_ = true;
    return qcore::result<void>::ok();
  }

  qcore::result<void> navigate_to(const std::string& url) override {
    navigate_to_called_ = true;
    last_navigate_to_url_ = url;
    return qcore::result<void>::ok();
  }

  void set_message_callback(std::function<void(std::string)> callback) override {
    message_callback_ = std::move(callback);
  }

  void set_process_failed_callback(
      std::function<void(process_failure_kind)> callback) override {
    process_failed_callback_ = std::move(callback);
  }

  void set_navigation_callback(
      std::function<bool(const std::string&)> callback) override {
    navigation_callback_ = std::move(callback);
  }

  // Test drivers: invoke the stored callbacks as the adapter would.
  void deliver_message(const std::string& json) {
    if (message_callback_ != nullptr) {
      message_callback_(json);
    }
  }

  void deliver_process_failed(process_failure_kind kind) {
    if (process_failed_callback_ != nullptr) {
      process_failed_callback_(kind);
    }
  }

  bool check_navigation(const std::string& url) {
    if (navigation_callback_ == nullptr) {
      return false;
    }
    return navigation_callback_(url);
  }

  bool create_called() const { return create_called_; }
  bool navigate_home_called() const { return navigate_home_called_; }
  bool reload_called() const { return reload_called_; }
  bool post_message_called() const { return post_message_called_; }
  bool close_called() const { return close_called_; }
  bool resize_called() const { return resize_called_; }
  bool set_visible_called() const { return set_visible_called_; }
  bool focus_called() const { return focus_called_; }
  bool navigate_to_called() const { return navigate_to_called_; }
  int last_resize_x() const { return last_resize_x_; }
  int last_resize_y() const { return last_resize_y_; }
  int last_resize_width() const { return last_resize_width_; }
  int last_resize_height() const { return last_resize_height_; }
  bool last_visible() const { return last_visible_; }
  const std::string& last_navigate_to_url() const {
    return last_navigate_to_url_;
  }
  const std::string& last_posted_message() const {
    return last_posted_message_;
  }
  bool has_message_callback() const { return message_callback_ != nullptr; }
  bool has_process_failed_callback() const {
    return process_failed_callback_ != nullptr;
  }
  bool has_navigation_callback() const {
    return navigation_callback_ != nullptr;
  }

 private:
  bool create_called_ = false;
  bool navigate_home_called_ = false;
  bool reload_called_ = false;
  bool post_message_called_ = false;
  bool close_called_ = false;
  bool resize_called_ = false;
  bool set_visible_called_ = false;
  bool focus_called_ = false;
  bool navigate_to_called_ = false;
  int last_resize_x_ = 0;
  int last_resize_y_ = 0;
  int last_resize_width_ = 0;
  int last_resize_height_ = 0;
  bool last_visible_ = false;
  std::string last_navigate_to_url_;
  std::string last_posted_message_;
  std::function<void(std::string)> message_callback_;
  std::function<void(process_failure_kind)> process_failed_callback_;
  std::function<bool(const std::string&)> navigation_callback_;
};

TEST(FakeWebview, AllOperationsSucceedAndAreRecorded) {
  fake_webview fake;
  EXPECT_TRUE(fake.create(nullptr).has_value());
  EXPECT_TRUE(fake.create_called());
  EXPECT_TRUE(fake.navigate_home().has_value());
  EXPECT_TRUE(fake.navigate_home_called());
  EXPECT_TRUE(fake.reload().has_value());
  EXPECT_TRUE(fake.reload_called());
  EXPECT_TRUE(fake.post_message("{\"v\":1}").has_value());
  EXPECT_TRUE(fake.post_message_called());
  EXPECT_EQ(fake.last_posted_message(), "{\"v\":1}");
  EXPECT_TRUE(fake.close().has_value());
  EXPECT_TRUE(fake.close_called());
}

TEST(FakeWebview, CallbacksStartUnset) {
  const fake_webview fake;
  EXPECT_FALSE(fake.has_message_callback());
  EXPECT_FALSE(fake.has_process_failed_callback());
  EXPECT_FALSE(fake.has_navigation_callback());
  // Invoking with no callback set is a silent no-op, not a crash.
  fake_webview mutable_fake;
  mutable_fake.deliver_message("{}");
  mutable_fake.deliver_process_failed(process_failure_kind::renderer);
  EXPECT_FALSE(mutable_fake.check_navigation("https://app.qassimz.local/"));
}

TEST(FakeWebview, MessageCallbackFeedsBridgeAndEchoesRequestId) {
  bridge b;
  EXPECT_TRUE(b.register_builtin_handlers().has_value());
  std::string response;
  fake_webview fake;
  fake.set_message_callback([&](const std::string& message) {
    const auto result = b.handle_incoming(message);
    ASSERT_TRUE(result.has_value());
    response = result.value();
  });
  EXPECT_TRUE(fake.has_message_callback());

  fake.deliver_message(
      "{\"v\":1,\"id\":\"req-42\",\"type\":\"host.ping\",\"payload\":{}}");
  const auto parsed = qcore::host::parse_json(response);
  ASSERT_TRUE(parsed.has_value());
  const json_value* id = parsed.value().find("id");
  ASSERT_NE(id, nullptr);
  EXPECT_EQ(id->as_string(), "req-42");
  const json_value* ok = parsed.value().find("ok");
  ASSERT_NE(ok, nullptr);
  EXPECT_TRUE(ok->as_boolean());
  const json_value* result = parsed.value().find("result");
  ASSERT_NE(result, nullptr);
  const json_value* pong = result->find("pong");
  ASSERT_NE(pong, nullptr);
  EXPECT_TRUE(pong->as_boolean());
}

TEST(FakeWebview, ProcessFailedCallbackFeedsRecoveryWithReload) {
  recovery rec;
  recovery_action last_action = recovery_action::none;
  fake_webview fake;
  fake.set_process_failed_callback([&](process_failure_kind kind) {
    last_action = rec.on_process_failed(kind);
  });
  EXPECT_TRUE(fake.has_process_failed_callback());

  fake.deliver_process_failed(process_failure_kind::renderer);
  EXPECT_EQ(last_action, recovery_action::reload);
  EXPECT_EQ(rec.state(), qcore::host::recovery_state::recovering);
  EXPECT_EQ(rec.failure_count(), 1u);
}

TEST(FakeWebview, ProcessFailedCallbackBrowserFailureShutsDown) {
  recovery rec;
  recovery_action last_action = recovery_action::none;
  fake_webview fake;
  fake.set_process_failed_callback([&](process_failure_kind kind) {
    last_action = rec.on_process_failed(kind);
  });
  fake.deliver_process_failed(process_failure_kind::browser);
  EXPECT_EQ(last_action, recovery_action::shutdown);
  EXPECT_EQ(rec.state(), qcore::host::recovery_state::failed);
}

TEST(FakeWebview, NavigationCallbackAppliesTheSecurityPolicy) {
  const security_policy policy;
  fake_webview fake;
  // Captured by reference: the callback is invoked synchronously below, so
  // `policy` outlives it; this also avoids copying the policy (and its
  // std::string members) into the std::function.
  fake.set_navigation_callback([&policy](const std::string& url) {
    return qcore::host::is_navigation_allowed(policy, url);
  });
  EXPECT_TRUE(fake.has_navigation_callback());
  EXPECT_TRUE(fake.check_navigation("https://app.qassimz.local/"));
  EXPECT_TRUE(fake.check_navigation("https://app.qassimz.local/index.html"));
  EXPECT_TRUE(fake.check_navigation("about:blank"));
  EXPECT_FALSE(fake.check_navigation("https://evil.com/"));
  EXPECT_FALSE(fake.check_navigation("file:///C:/x.html"));
  EXPECT_FALSE(fake.check_navigation("http://app.qassimz.local/"));
}

TEST(FakeWebview, PostedEventHasNoIdField) {
  bridge b;
  fake_webview fake;
  const std::string event = b.make_event(
      "host.event.recovered",
      json_value::object({{"attempt", json_value::integer(1)}}));
  EXPECT_TRUE(fake.post_message(event).has_value());
  EXPECT_TRUE(fake.post_message_called());

  const auto parsed = qcore::host::parse_json(fake.last_posted_message());
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed.value().find("id"), nullptr);
  const json_value* type = parsed.value().find("type");
  ASSERT_NE(type, nullptr);
  EXPECT_EQ(type->as_string(), "host.event.recovered");
  const json_value* payload = parsed.value().find("payload");
  ASSERT_NE(payload, nullptr);
  const json_value* attempt = payload->find("attempt");
  ASSERT_NE(attempt, nullptr);
  EXPECT_DOUBLE_EQ(attempt->as_number(), 1.0);
}

TEST(FakeWebview, SdkVersionIsPinned) {
  EXPECT_EQ(qcore::host::kWebView2SdkVersion, "1.0.4370.26");
}

}  // namespace

// The startup hop vocabulary is what a stalled start reports, so the two request
// hops are tested here rather than only observed in a log: a run that stalls
// inside CreateCoreWebView2Controller has to be distinguishable from one whose
// callback never came back, and that distinction lives in these names.
TEST(StartupHop, RequestHopsAreNamedAndOrderedBetweenTheirCompletions) {
  using qcore::host::startup_hop;
  using qcore::host::startup_hop_name;
  EXPECT_STREQ(startup_hop_name(startup_hop::controller_requested),
               "controller requested");
  EXPECT_STREQ(startup_hop_name(startup_hop::navigation_requested),
               "navigation requested");
  // The chain order is what makes a report readable: a request always precedes
  // the completion it belongs to, and the environment hops bracket the rest.
  EXPECT_LT(static_cast<int>(startup_hop::environment_requested),
            static_cast<int>(startup_hop::environment_created));
  EXPECT_LT(static_cast<int>(startup_hop::environment_created),
            static_cast<int>(startup_hop::controller_requested));
  EXPECT_LT(static_cast<int>(startup_hop::controller_requested),
            static_cast<int>(startup_hop::controller_created));
  EXPECT_LT(static_cast<int>(startup_hop::controller_created),
            static_cast<int>(startup_hop::navigation_requested));
  EXPECT_LT(static_cast<int>(startup_hop::navigation_requested),
            static_cast<int>(startup_hop::navigation_completed));
}

// Every hop the chain can report has a slot in the snapshot's array; a hop with
// no slot would be recorded in the log and lost from the report.
TEST(StartupHop, TheProgressArrayHasASlotForEveryHop) {
  qcore::host::startup_progress progress;
  EXPECT_GE(progress.hops.size(),
            static_cast<std::size_t>(qcore::host::startup_hop::navigation_completed));
}
