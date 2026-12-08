// Real GoogleTest suite for the Phase 2 qcore-base foundation slice:
// error, result, config, scope_exit and unique_resource.
// No placeholders, no skipped tests: every test asserts real behaviour.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "gtest/gtest.h"
#include "qcore/config.hpp"
#include "qcore/path_text.hpp"
#include "qcore/error.hpp"
#include "qcore/resource.hpp"
#ifdef _WIN32
#include "qcore/win32_handle.hpp"
#endif
#include "qcore/result.hpp"

namespace {

qcore::error TestError(int code) {
  return qcore::make_error(code, "test error", "test");
}

// ---------------------------------------------------------------------------
// error
// ---------------------------------------------------------------------------

TEST(Error, ToStringFormat) {
  const qcore::error err{qcore::errors::kNotFound, "missing thing", "config"};
  EXPECT_EQ(err.to_string(), "[config:1] missing thing");
}

TEST(Error, Equality) {
  const qcore::error a{qcore::errors::kIoError, "disk full", "io"};
  const qcore::error b{qcore::errors::kIoError, "disk full", "io"};
  const qcore::error c{qcore::errors::kIoError, "other", "io"};
  const qcore::error d{qcore::errors::kInternal, "disk full", "io"};
  const qcore::error e{qcore::errors::kIoError, "disk full", "other"};
  EXPECT_EQ(a, b);
  EXPECT_NE(a, c);
  EXPECT_NE(a, d);
  EXPECT_NE(a, e);
}

TEST(Error, MakeErrorAndCodes) {
  EXPECT_EQ(qcore::errors::kOk, 0);
  EXPECT_EQ(qcore::errors::kNotFound, 1);
  EXPECT_EQ(qcore::errors::kInvalidArgument, 2);
  EXPECT_EQ(qcore::errors::kIoError, 3);
  EXPECT_EQ(qcore::errors::kUnsupported, 4);
  EXPECT_EQ(qcore::errors::kInternal, 5);
  const qcore::error err =
      qcore::make_error(qcore::errors::kUnsupported, "nope", "core");
  EXPECT_EQ(err.code, qcore::errors::kUnsupported);
  EXPECT_EQ(err.message, "nope");
  EXPECT_EQ(err.category, "core");
  EXPECT_EQ(err.to_string(), "[core:4] nope");
}

// ---------------------------------------------------------------------------
// result<T>
// ---------------------------------------------------------------------------

TEST(Result, OkPath) {
  const auto r = qcore::result<int>::ok(42);
  EXPECT_TRUE(r.has_value());
  EXPECT_EQ(r.value(), 42);
  EXPECT_EQ(r.value_or(7), 42);
}

TEST(Result, ErrPath) {
  const auto r = qcore::result<int>::err(TestError(qcore::errors::kNotFound));
  EXPECT_FALSE(r.has_value());
  EXPECT_EQ(r.error().code, qcore::errors::kNotFound);
  EXPECT_EQ(r.error().message, "test error");
  EXPECT_EQ(r.value_or(7), 7);
}

TEST(Result, AndThenChainsOnSuccess) {
  const auto r = qcore::result<int>::ok(2)
                     .and_then([](int v) { return qcore::result<int>::ok(v * 3); })
                     .and_then([](int v) { return qcore::result<int>::ok(v + 1); });
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r.value(), 7);
}

TEST(Result, AndThenShortCircuitsOnError) {
  int calls = 0;
  const auto r =
      qcore::result<int>::err(TestError(qcore::errors::kInternal))
          .and_then([&](int v) {
            ++calls;
            return qcore::result<int>::ok(v);
          });
  EXPECT_FALSE(r.has_value());
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(r.error().code, qcore::errors::kInternal);
}

TEST(Result, AndThenPropagatesLaterError) {
  const auto r = qcore::result<int>::ok(5).and_then(
      [](int) { return qcore::result<int>::err(TestError(qcore::errors::kInvalidArgument)); });
  EXPECT_FALSE(r.has_value());
  EXPECT_EQ(r.error().code, qcore::errors::kInvalidArgument);
}

TEST(Result, TransformOnValueAndError) {
  int calls = 0;
  const auto ok = qcore::result<int>::ok(3).transform([&](int v) {
    ++calls;
    return v * 10;
  });
  ASSERT_TRUE(ok.has_value());
  EXPECT_EQ(ok.value(), 30);
  EXPECT_EQ(calls, 1);
  const auto err = qcore::result<int>::err(TestError(qcore::errors::kInternal))
                       .transform([&](int v) {
                         ++calls;
                         return v * 10;
                       });
  EXPECT_FALSE(err.has_value());
  EXPECT_EQ(err.error().code, qcore::errors::kInternal);
  EXPECT_EQ(calls, 1);
}

TEST(Result, TransformCanReturnVoid) {
  int calls = 0;
  const auto r = qcore::result<int>::ok(1).transform([&](int) { ++calls; });
  EXPECT_TRUE(r.has_value());
  EXPECT_EQ(calls, 1);
}

TEST(Result, OrElseRecoversFromError) {
  int calls = 0;
  const auto recovered =
      qcore::result<int>::err(TestError(qcore::errors::kNotFound))
          .or_else([&](const qcore::error& e) {
            ++calls;
            EXPECT_EQ(e.code, qcore::errors::kNotFound);
            return qcore::result<int>::ok(99);
          });
  ASSERT_TRUE(recovered.has_value());
  EXPECT_EQ(recovered.value(), 99);
  EXPECT_EQ(calls, 1);
  const auto kept = qcore::result<int>::ok(1).or_else(
      [&](const qcore::error&) { ++calls; return qcore::result<int>::ok(2); });
  ASSERT_TRUE(kept.has_value());
  EXPECT_EQ(kept.value(), 1);
  EXPECT_EQ(calls, 1);
}

TEST(Result, CopyableWhenValueIsCopyable) {
  const auto original = qcore::result<std::string>::ok("hello");
  auto copy = original;
  EXPECT_EQ(copy.value(), "hello");
  // Assigning to the copy proves it is an independent copy, not a reference.
  copy = qcore::result<std::string>::ok("world");
  EXPECT_EQ(copy.value(), "world");
  EXPECT_EQ(original.value(), "hello");
}

TEST(Result, ValueAndErrorOnRvalue) {
  // The const&& overloads: calling value()/error() on a temporary or a
  // moved-from result compiles and returns the held value/error.
  EXPECT_EQ(qcore::result<int>::ok(5).value(), 5);
  EXPECT_EQ(std::move(qcore::result<int>::ok(5)).value(), 5);
  const auto err = qcore::result<int>::err(TestError(qcore::errors::kNotFound));
  // NOTE: std::move on the const result is deliberate — it selects the
  // const&& error() overload under test here (local clang-tidy 18 flags
  // performance-move-const-arg; CI clang-tidy 22.1.8 does not, run #31).
  // static_cast spells the same overload selection without the move.
  EXPECT_EQ(static_cast<const qcore::result<int>&&>(err).error().code,
            qcore::errors::kNotFound);
  auto move_only =
      qcore::result<std::unique_ptr<int>>::ok(std::make_unique<int>(9));
  EXPECT_EQ(*std::move(move_only).value(), 9);
}

TEST(Result, MovableWhenValueIsMoveOnly) {
  auto original =
      qcore::result<std::unique_ptr<int>>::ok(std::make_unique<int>(42));
  EXPECT_TRUE(original.has_value());
  auto moved = std::move(original);
  ASSERT_TRUE(moved.has_value());
  EXPECT_EQ(*moved.value(), 42);
  // and_then reads a move-only value through a const reference.
  const auto doubled = moved.and_then(
      [](const std::unique_ptr<int>& p) { return qcore::result<int>::ok(*p * 2); });
  ASSERT_TRUE(doubled.has_value());
  EXPECT_EQ(doubled.value(), 84);
}

// Move-out (ADDITIVE, Phase 03 hardening Wave 1): value() && and
// take_value() && move the held value out of an rvalue result, which the
// const-only API could not express. These tests are the compatibility
// proof that the new overloads work AND that the old const overloads
// above still behave exactly as before.
TEST(Result, TakeValueMovesUniquePtrOut) {
  auto move_only =
      qcore::result<std::unique_ptr<int>>::ok(std::make_unique<int>(9));
  std::unique_ptr<int> taken = std::move(move_only).take_value();
  ASSERT_NE(taken, nullptr);
  EXPECT_EQ(*taken, 9);
}

TEST(Result, ValueRvalueOverloadMovesOut) {
  auto move_only =
      qcore::result<std::unique_ptr<int>>::ok(std::make_unique<int>(7));
  // value() && returns T&&: it move-constructs the unique_ptr out.
  std::unique_ptr<int> taken = std::move(move_only).value();
  ASSERT_NE(taken, nullptr);
  EXPECT_EQ(*taken, 7);
  // And on a copyable value it still yields the value.
  EXPECT_EQ(qcore::result<int>::ok(5).value(), 5);
  EXPECT_EQ(std::move(qcore::result<std::string>::ok("hi")).take_value(),
            "hi");
}

TEST(Result, ConstValueOverloadUnchanged) {
  // The pre-existing const overloads keep their exact behaviour: a const
  // result still yields a const reference, and copying still copies.
  const auto r = qcore::result<std::string>::ok("hello");
  const std::string& ref = r.value();
  EXPECT_EQ(ref, "hello");
  // Copying still copies: a by-value copy keeps its own value. (A named
  // `const auto copy = r;` trips performance-unnecessary-copy-initialization,
  // so the copy is made as a temporary instead — the copy constructor
  // still runs, and the original stays intact.)
  EXPECT_EQ(qcore::result<std::string>(r).value(), "hello");
  EXPECT_EQ(r.value(), "hello");
}

// ---------------------------------------------------------------------------
// result<void>
// ---------------------------------------------------------------------------

TEST(ResultVoid, OkAndErr) {
  const auto ok = qcore::result<void>::ok();
  EXPECT_TRUE(ok.has_value());
  ok.value();  // Returns void; must compile and not crash.
  const auto err = qcore::result<void>::err(TestError(qcore::errors::kIoError));
  EXPECT_FALSE(err.has_value());
  EXPECT_EQ(err.error().code, qcore::errors::kIoError);
}

TEST(ResultVoid, AndThenAndTransform) {
  int and_calls = 0;
  const auto chained = qcore::result<void>::ok()
                           .and_then([&]() {
                             ++and_calls;
                             return qcore::result<int>::ok(5);
                           })
                           .transform([](int v) { return v + 1; });
  ASSERT_TRUE(chained.has_value());
  EXPECT_EQ(chained.value(), 6);
  EXPECT_EQ(and_calls, 1);

  int transform_calls = 0;
  const auto void_result =
      qcore::result<void>::ok().transform([&]() { ++transform_calls; });
  EXPECT_TRUE(void_result.has_value());
  EXPECT_EQ(transform_calls, 1);
}

TEST(ResultVoid, ErrorShortCircuits) {
  int and_calls = 0;
  int transform_calls = 0;
  const auto err = qcore::result<void>::err(TestError(qcore::errors::kInternal));
  const auto and_result = err.and_then([&]() {
    ++and_calls;
    return qcore::result<int>::ok(1);
  });
  EXPECT_FALSE(and_result.has_value());
  EXPECT_EQ(and_calls, 0);
  const auto transform_result = err.transform([&]() {
    ++transform_calls;
    return 1;
  });
  EXPECT_FALSE(transform_result.has_value());
  EXPECT_EQ(transform_calls, 0);
}

TEST(ResultVoid, OrElseRecovers) {
  int calls = 0;
  const auto recovered =
      qcore::result<void>::err(TestError(qcore::errors::kInternal))
          .or_else([&](const qcore::error&) {
            ++calls;
            return qcore::result<void>::ok();
          });
  EXPECT_TRUE(recovered.has_value());
  EXPECT_EQ(calls, 1);
  const auto kept = qcore::result<void>::ok().or_else(
      [&](const qcore::error&) { ++calls; return qcore::result<void>::ok(); });
  EXPECT_TRUE(kept.has_value());
  EXPECT_EQ(calls, 1);
}

// ---------------------------------------------------------------------------
// config
// ---------------------------------------------------------------------------

// BASE-03 (defect sweep Commit 3): a missing config file under an
// Arabic-named folder must produce an error message, not throw —
// path.string() throws on Windows for paths the ANSI code page
// cannot represent; the message is built with path_to_utf8 now.
TEST(Config, MissingArabicPathErrorDoesNotThrow) {
  const std::filesystem::path missing =
      std::filesystem::temp_directory_path() /
      std::filesystem::path(u8"\u0645\u062c\u0644\u062f") /
      "missing.cfg";
  qcore::result<qcore::config> loaded = qcore::config::from_string("");
  EXPECT_NO_THROW(loaded = qcore::config::load_file(missing));
  ASSERT_FALSE(loaded.has_value());
  EXPECT_NE(loaded.error().message.find(
                qcore::path_to_utf8(missing.parent_path().filename())),
            std::string::npos);
}

TEST(Config, FromStringValid) {
  const auto loaded = qcore::config::from_string(
      "# comment\n"
      "  # indented comment\n"
      "\n"
      "app.name = qassimz\n"
      "app.port = 8080\n"
      "app.debug = true\n"
      "app.ratio = 3.5\n"
      "app.empty =\n");
  ASSERT_TRUE(loaded.has_value());
  const qcore::config& cfg = loaded.value();
  EXPECT_EQ(cfg.get_string("app.name").value(), "qassimz");
  EXPECT_EQ(cfg.get_int("app.port").value(), 8080);
  EXPECT_EQ(cfg.get_bool("app.debug").value(), true);
  EXPECT_DOUBLE_EQ(cfg.get_double("app.ratio").value(), 3.5);
  EXPECT_EQ(cfg.get_string("app.empty").value(), "");
  EXPECT_TRUE(cfg.contains("app.name"));
  EXPECT_FALSE(cfg.contains("app.missing"));
}

TEST(Config, DuplicateKeyReportsLineNumber) {
  const auto loaded = qcore::config::from_string("a = 1\nb = 2\na = 3\n");
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(loaded.error().message.find("line 3"), std::string::npos);
  EXPECT_NE(loaded.error().message.find("'a'"), std::string::npos);
}

TEST(Config, MalformedLineReportsLineNumber) {
  const auto loaded =
      qcore::config::from_string("a = 1\nthis line has no equals\n");
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code, qcore::errors::kInvalidArgument);
  EXPECT_NE(loaded.error().message.find("line 2"), std::string::npos);
}

TEST(Config, InvalidKeyRejected) {
  EXPECT_FALSE(qcore::config::from_string("App.Name = x\n").has_value());
  EXPECT_FALSE(qcore::config::from_string("= x\n").has_value());
  EXPECT_FALSE(qcore::config::from_string("has space = x\n").has_value());
}

TEST(Config, MissingKeyIsNotFound) {
  const auto loaded = qcore::config::from_string("a = 1\n");
  ASSERT_TRUE(loaded.has_value());
  const auto missing = loaded.value().get_string("nope");
  EXPECT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::errors::kNotFound);
  const auto missing_int = loaded.value().get_int("nope");
  EXPECT_EQ(missing_int.error().code, qcore::errors::kNotFound);
}

TEST(Config, BadIntRejectsTrailingJunkAndOverflow) {
  const auto junk = qcore::config::from_string("a = 12x\n");
  ASSERT_TRUE(junk.has_value());
  const auto junk_int = junk.value().get_int("a");
  EXPECT_FALSE(junk_int.has_value());
  EXPECT_EQ(junk_int.error().code, qcore::errors::kInvalidArgument);

  const auto overflow =
      qcore::config::from_string("a = 99999999999999999999999999\n");
  ASSERT_TRUE(overflow.has_value());
  EXPECT_FALSE(overflow.value().get_int("a").has_value());

  const auto fraction = qcore::config::from_string("a = 12.5\n");
  ASSERT_TRUE(fraction.has_value());
  EXPECT_FALSE(fraction.value().get_int("a").has_value());

  const auto negative = qcore::config::from_string("a = -42\n");
  ASSERT_TRUE(negative.has_value());
  EXPECT_EQ(negative.value().get_int("a").value(), -42);
}

TEST(Config, BadBoolRejected) {
  const auto loaded = qcore::config::from_string(
      "a = yes\nb = True\nc = false\nd = 0\ne = 1\nf = true\n");
  ASSERT_TRUE(loaded.has_value());
  const qcore::config& cfg = loaded.value();
  EXPECT_FALSE(cfg.get_bool("a").has_value());
  EXPECT_EQ(cfg.get_bool("a").error().code, qcore::errors::kInvalidArgument);
  EXPECT_FALSE(cfg.get_bool("b").has_value());
  EXPECT_EQ(cfg.get_bool("c").value(), false);
  EXPECT_EQ(cfg.get_bool("d").value(), false);
  EXPECT_EQ(cfg.get_bool("e").value(), true);
  EXPECT_EQ(cfg.get_bool("f").value(), true);
}

TEST(Config, BadDoubleRejected) {
  const auto loaded =
      qcore::config::from_string("a = 1.2.3\nb = abc\nc = -0.5\nd = 2\n");
  ASSERT_TRUE(loaded.has_value());
  const qcore::config& cfg = loaded.value();
  EXPECT_FALSE(cfg.get_double("a").has_value());
  EXPECT_EQ(cfg.get_double("a").error().code, qcore::errors::kInvalidArgument);
  EXPECT_FALSE(cfg.get_double("b").has_value());
  EXPECT_DOUBLE_EQ(cfg.get_double("c").value(), -0.5);
  EXPECT_DOUBLE_EQ(cfg.get_double("d").value(), 2.0);
}

TEST(Config, SetRoundTrips) {
  qcore::config cfg;
  ASSERT_TRUE(cfg.set("a", "hello").has_value());
  ASSERT_TRUE(cfg.set("b", std::int64_t{-7}).has_value());
  ASSERT_TRUE(cfg.set("c", true).has_value());
  ASSERT_TRUE(cfg.set("d", 2.5).has_value());
  EXPECT_EQ(cfg.get_string("a").value(), "hello");
  EXPECT_EQ(cfg.get_int("b").value(), -7);
  EXPECT_EQ(cfg.get_bool("c").value(), true);
  EXPECT_DOUBLE_EQ(cfg.get_double("d").value(), 2.5);
  EXPECT_FALSE(cfg.set("BAD KEY", "x").has_value());
  EXPECT_EQ(cfg.set("BAD KEY", "x").error().code,
            qcore::errors::kInvalidArgument);
  const std::vector<std::string> keys = cfg.keys();
  EXPECT_EQ(keys.size(), 4u);
  EXPECT_TRUE(std::is_sorted(keys.begin(), keys.end()));
}

TEST(Config, LoadFileMissingIsIoError) {
  const auto loaded =
      qcore::config::load_file("definitely-not-a-real-config-12345.cfg");
  EXPECT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code, qcore::errors::kIoError);
}

TEST(Config, LoadFileRejectsOversizedFile) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "qcore-config-oversized.cfg";
  {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(out.is_open());
    const std::string oversized(1024 * 1024 + 1, 'a');
    out << oversized;
  }
  const auto loaded = qcore::config::load_file(path);
  EXPECT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code, qcore::errors::kIoError);
  EXPECT_NE(loaded.error().message.find("exceeds size limit"),
            std::string::npos);
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

TEST(Config, LoadFileAcceptsFileAtExactlySizeCap) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "qcore-config-at-cap.cfg";
  {
    std::ofstream out(path, std::ios::binary);
    ASSERT_TRUE(out.is_open());
    std::string content = "port = 1234\n";
    content += '#';
    content.append((std::size_t{1024} * std::size_t{1024}) - content.size() - 1,
                   'a');
    content += '\n';
    ASSERT_EQ(content.size(), std::size_t{1024} * std::size_t{1024});
    out << content;
  }
  const auto loaded = qcore::config::load_file(path);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded.value().get_int("port").value(), 1234);
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

TEST(Config, LoadFileRoundTrip) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "qcore-foundation-test.cfg";
  {
    std::ofstream out(path);
    ASSERT_TRUE(out.is_open());
    out << "# temp\nport = 1234\n";
  }
  const auto loaded = qcore::config::load_file(path);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded.value().get_int("port").value(), 1234);
  std::error_code ec;
  std::filesystem::remove(path, ec);
  EXPECT_FALSE(ec);
}

// --- Environment tests: set a variable, restore it on scope exit. ---------

void SetTestEnv(const char* name, const char* value) {
#ifdef _WIN32
  const BOOL ok = ::SetEnvironmentVariableA(name, value);
  ASSERT_TRUE(ok != 0);
#else
  const int rc = ::setenv(name, value, 1);
  ASSERT_EQ(rc, 0);
#endif
}

void ClearTestEnv(const char* name) {
#ifdef _WIN32
  const BOOL ok = ::SetEnvironmentVariableA(name, nullptr);
  ASSERT_TRUE(ok != 0);
#else
  const int rc = ::unsetenv(name);
  ASSERT_EQ(rc, 0);
#endif
}

class EnvVarGuard {
 public:
  EnvVarGuard(const char* name, const char* value) : name_(name) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)  // std::getenv is fine here: single-threaded
    // test guard; the returned value is copied into saved_ immediately.
#endif
    const char* const original = std::getenv(name);
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    had_original_ = (original != nullptr);
    if (had_original_) {
      saved_ = original;
    }
    SetTestEnv(name, value);
  }

  ~EnvVarGuard() {
    if (had_original_) {
      SetTestEnv(name_.c_str(), saved_.c_str());
    } else {
      ClearTestEnv(name_.c_str());
    }
  }

  EnvVarGuard(const EnvVarGuard&) = delete;
  EnvVarGuard& operator=(const EnvVarGuard&) = delete;
  EnvVarGuard(EnvVarGuard&&) = delete;
  EnvVarGuard& operator=(EnvVarGuard&&) = delete;

 private:
  std::string name_;
  std::string saved_;
  bool had_original_ = false;
};

TEST(Config, LoadEnvironmentStripsPrefixAndLowercases) {
  const EnvVarGuard foo_guard("QCORE_TEST_FOO", "bar");
  const EnvVarGuard port_guard("QCORE_TEST_PORT", "9090");
  qcore::config cfg;
  const auto loaded = cfg.load_environment("QCORE_");
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(cfg.get_string("test_foo").value(), "bar");
  EXPECT_EQ(cfg.get_int("test_port").value(), 9090);
}

TEST(Config, LoadEnvironmentOverridesExistingKey) {
  qcore::config cfg;
  ASSERT_TRUE(cfg.set("test_mode", "file").has_value());
  const EnvVarGuard guard("QCORE_TEST_MODE", "env");
  const auto loaded = cfg.load_environment("QCORE_");
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(cfg.get_string("test_mode").value(), "env");
}

TEST(Config, LoadEnvironmentRejectsInvalidKey) {
  const EnvVarGuard guard("QCORE_BAD-KEY", "x");
  qcore::config cfg;
  const auto loaded = cfg.load_environment("QCORE_");
  EXPECT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code, qcore::errors::kInvalidArgument);
}

TEST(Config, WrongTypedGettersReturnInvalidArgument) {
  const auto loaded = qcore::config::from_string(
      "port = 8080\nflag = true\nratio = 1.5\nword = hello\nempty =\n"
      "plus = +12\nspaced = 12 \n");
  ASSERT_TRUE(loaded.has_value());
  const qcore::config& cfg = loaded.value();
  // Wrong-type reads are kInvalidArgument, not kNotFound (the key exists).
  EXPECT_EQ(cfg.get_int("flag").error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(cfg.get_bool("port").error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(cfg.get_double("word").error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(cfg.get_int("ratio").error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(cfg.get_bool("ratio").error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(cfg.get_bool("word").error().code, qcore::errors::kInvalidArgument);
  // Empty value parses as nothing.
  EXPECT_EQ(cfg.get_int("empty").error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(cfg.get_bool("empty").error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(cfg.get_double("empty").error().code,
            qcore::errors::kInvalidArgument);
  // "+12" is rejected by the strict integer parser (see config.hpp).
  EXPECT_EQ(cfg.get_int("plus").error().code, qcore::errors::kInvalidArgument);
  // A numeric string reads back as a double, and any value as a string.
  EXPECT_DOUBLE_EQ(cfg.get_double("port").value(), 8080.0);
  EXPECT_EQ(cfg.get_string("port").value(), "8080");
  EXPECT_EQ(cfg.get_string("flag").value(), "true");
  // Values are trimmed: "12 " (trailing space) parses as 12.
  EXPECT_EQ(cfg.get_int("spaced").value(), 12);
}

TEST(Config, FromStringTrimsWhitespaceAndKeepsInlineHash) {
  const auto loaded = qcore::config::from_string(
      "  padded.key   =   v  \n"
      "hash = a#b\n");
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded.value().get_string("padded.key").value(), "v");
  // A '#' later in a line is part of the value, not a comment.
  EXPECT_EQ(loaded.value().get_string("hash").value(), "a#b");
}

TEST(Config, SetStringLiteralUsesStringOverloadNotBool) {
  qcore::config cfg;
  // A literal must bind to the const char* overload: the bool overload
  // would store "true" for any non-null pointer.
  ASSERT_TRUE(cfg.set("a", "hello").has_value());
  EXPECT_EQ(cfg.get_string("a").value(), "hello");
  ASSERT_TRUE(cfg.set("b", "false").has_value());
  EXPECT_EQ(cfg.get_string("b").value(), "false");
  EXPECT_EQ(cfg.get_bool("b").value(), false);
  const char* text = "world";
  ASSERT_TRUE(cfg.set("c", text).has_value());
  EXPECT_EQ(cfg.get_string("c").value(), "world");
  // The bool overload itself still stores "true"/"false".
  ASSERT_TRUE(cfg.set("d", true).has_value());
  EXPECT_EQ(cfg.get_string("d").value(), "true");
  EXPECT_EQ(cfg.get_bool("d").value(), true);
  ASSERT_TRUE(cfg.set("e", false).has_value());
  EXPECT_EQ(cfg.get_string("e").value(), "false");
  // A null const char* is an error, not a crash.
  const auto null_set = cfg.set("f", static_cast<const char*>(nullptr));
  EXPECT_FALSE(null_set.has_value());
  EXPECT_EQ(null_set.error().code, qcore::errors::kInvalidArgument);
  EXPECT_FALSE(cfg.contains("f"));
}

TEST(Config, SetDoubleAndIntRoundTrip) {
  qcore::config cfg;
  ASSERT_TRUE(cfg.set("d", 2.5).has_value());
  EXPECT_DOUBLE_EQ(cfg.get_double("d").value(), 2.5);
  EXPECT_EQ(cfg.get_string("d").value(), "2.5");
  ASSERT_TRUE(cfg.set("i", std::int64_t{-7}).has_value());
  EXPECT_EQ(cfg.get_string("i").value(), "-7");
  EXPECT_EQ(cfg.get_int("i").value(), -7);
}

// ---------------------------------------------------------------------------
// scope_exit
// ---------------------------------------------------------------------------

// Shared callable type so two guards can be move-assigned into each other
// (two distinct lambdas have distinct types and cannot be assigned).
struct CountingNoexcept {
  int* count = nullptr;
  void operator()() const noexcept {
    if (count != nullptr) {
      ++(*count);
    }
  }
};

TEST(ScopeExit, RunsOnNormalExit) {
  int calls = 0;
  {
    const qcore::scope_exit guard([&]() noexcept { ++calls; });
    EXPECT_EQ(calls, 0);
  }
  EXPECT_EQ(calls, 1);
}

TEST(ScopeExit, RunsDuringStackUnwinding) {
  int calls = 0;
  try {
    const qcore::scope_exit guard([&]() noexcept { ++calls; });
    throw std::runtime_error("boom");
  } catch (const std::runtime_error& e) {
    EXPECT_STREQ(e.what(), "boom");
  }
  EXPECT_EQ(calls, 1);
}

TEST(ScopeExit, DismissPreventsRun) {
  int calls = 0;
  {
    qcore::scope_exit guard([&]() noexcept { ++calls; });
    guard.dismiss();
    EXPECT_FALSE(guard.active());
  }
  EXPECT_EQ(calls, 0);
}

TEST(ScopeExit, MoveTransfersResponsibility) {
  int calls = 0;
  auto on_exit = [&]() noexcept { ++calls; };
  {
    qcore::scope_exit first(on_exit);
    qcore::scope_exit<decltype(on_exit)> second(std::move(first));
    EXPECT_EQ(calls, 0);
    // Moved-from scope_exit is defined to be inactive; active() is the
    // documented way to observe that (false positive for use-after-move).
    // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_FALSE(first.active());
    EXPECT_TRUE(second.active());
  }
  EXPECT_EQ(calls, 1);
}

TEST(ScopeExit, MoveAssignmentRunsOldCallable) {
  int first_calls = 0;
  int second_calls = 0;
  {
    qcore::scope_exit<CountingNoexcept> first(CountingNoexcept{&first_calls});
    qcore::scope_exit<CountingNoexcept> second(
        CountingNoexcept{&second_calls});
    second = std::move(first);
    // Assigning runs second's OLD callable immediately...
    EXPECT_EQ(second_calls, 1);
    EXPECT_EQ(first_calls, 0);
    // Moved-from scope_exit is defined to be inactive; active() is the
    // documented way to observe that (false positive for use-after-move).
    // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_FALSE(first.active());
    EXPECT_TRUE(second.active());
  }
  // ...and second now owns first's callable, which runs at scope exit.
  EXPECT_EQ(first_calls, 1);
  EXPECT_EQ(second_calls, 1);
}

TEST(ScopeExit, ScopeGuardAliasWorks) {
  int calls = 0;
  {
    const qcore::scope_guard guard([&]() noexcept { ++calls; });
  }
  EXPECT_EQ(calls, 1);
}

// ---------------------------------------------------------------------------
// unique_resource
// ---------------------------------------------------------------------------

struct CountingDeleter {
  int* releases = nullptr;
  int* last_value = nullptr;

  void operator()(int value) const noexcept {
    if (releases != nullptr) {
      ++(*releases);
    }
    if (last_value != nullptr) {
      *last_value = value;
    }
  }
};

TEST(UniqueResource, MoveNoexceptReflectsResourceTraits) {
  struct ThrowingMove {
    int value = 0;
    ThrowingMove() = default;
    ~ThrowingMove() = default;
    ThrowingMove(const ThrowingMove&) = delete;
    ThrowingMove& operator=(const ThrowingMove&) = delete;
    explicit ThrowingMove(int v) : value(v) {}
    ThrowingMove(ThrowingMove&& other) noexcept(false)
        : value(other.value) {}
    ThrowingMove& operator=(ThrowingMove&& other) noexcept(false) {
      value = other.value;
      return *this;
    }
    bool operator==(const ThrowingMove&) const = default;
  };
  struct ThrowingMoveDeleter {
    void operator()(const ThrowingMove&) const noexcept {}
  };
  using ThrowingResource =
      qcore::unique_resource<ThrowingMove, ThrowingMoveDeleter>;
  static_assert(!std::is_nothrow_move_constructible_v<ThrowingResource>);
  static_assert(!std::is_nothrow_move_assignable_v<ThrowingResource>);
  using IntResource = qcore::unique_resource<int, CountingDeleter>;
  static_assert(std::is_nothrow_move_constructible_v<IntResource>);
  static_assert(std::is_nothrow_move_assignable_v<IntResource>);
  SUCCEED();
}

TEST(UniqueResource, ClosesOnDestruction) {
  int releases = 0;
  int last_value = 0;
  {
    const qcore::unique_resource<int, CountingDeleter> res(
        42, CountingDeleter{&releases, &last_value});
    EXPECT_TRUE(static_cast<bool>(res));
    EXPECT_EQ(res.get(), 42);
    EXPECT_EQ(releases, 0);
  }
  EXPECT_EQ(releases, 1);
  EXPECT_EQ(last_value, 42);
}

TEST(UniqueResource, ReleaseTransfersOwnership) {
  int releases = 0;
  int last_value = 0;
  int released = 0;
  {
    qcore::unique_resource<int, CountingDeleter> res(
        42, CountingDeleter{&releases, &last_value});
    released = res.release();
    EXPECT_FALSE(static_cast<bool>(res));
    EXPECT_EQ(released, 42);
  }
  EXPECT_EQ(releases, 0);
}

TEST(UniqueResource, ResetReleasesOldValue) {
  int releases = 0;
  int last_value = 0;
  {
    qcore::unique_resource<int, CountingDeleter> res(
        42, CountingDeleter{&releases, &last_value});
    res.reset(7);
    EXPECT_EQ(releases, 1);
    EXPECT_EQ(last_value, 42);
    EXPECT_EQ(res.get(), 7);
    EXPECT_TRUE(static_cast<bool>(res));
    res.reset();
    EXPECT_EQ(releases, 2);
    EXPECT_EQ(last_value, 7);
    EXPECT_FALSE(static_cast<bool>(res));
    EXPECT_EQ(res.get(), 0);
  }
  EXPECT_EQ(releases, 2);
}

TEST(UniqueResource, MoveTransfersOwnership) {
  int releases = 0;
  int last_value = 0;
  {
    qcore::unique_resource<int, CountingDeleter> first(
        42, CountingDeleter{&releases, &last_value});
    qcore::unique_resource<int, CountingDeleter> second(std::move(first));
    // Moved-from unique_resource is defined to be empty; operator bool is
    // the documented way to observe that (false positive for use-after-move).
    // NOLINTNEXTLINE(bugprone-use-after-move)
    EXPECT_FALSE(static_cast<bool>(first));
    EXPECT_TRUE(static_cast<bool>(second));
    EXPECT_EQ(second.get(), 42);
  }
  EXPECT_EQ(releases, 1);
  EXPECT_EQ(last_value, 42);
}

TEST(UniqueResource, ClosesDuringStackUnwinding) {
  int releases = 0;
  int last_value = 0;
  try {
    const qcore::unique_resource<int, CountingDeleter> res(
        42, CountingDeleter{&releases, &last_value});
    throw std::runtime_error("boom");
  } catch (const std::runtime_error&) {
    // The catch only stops the exception: by the time it runs, the stack
    // has unwound and the resource must already be released.
    EXPECT_EQ(releases, 1);
  }
  EXPECT_EQ(releases, 1);
  EXPECT_EQ(last_value, 42);
}

TEST(UniqueResource, EmptyResourceOwnsNothing) {
  int releases = 0;
  int last_value = 0;
  {
    const qcore::unique_resource<int, CountingDeleter> res(
        0, CountingDeleter{&releases, &last_value});
    EXPECT_FALSE(static_cast<bool>(res));
  }
  EXPECT_EQ(releases, 0);
}

TEST(UniqueResource, SelfResetDoesNotRelease) {
  // reset(get()) while owning must be a no-op: releasing first would
  // close the resource and then re-own the closed value (double
  // release at destruction).
  int releases = 0;
  int last_value = 0;
  {
    qcore::unique_resource<int, CountingDeleter> res(
        42, CountingDeleter{&releases, &last_value});
    res.reset(res.get());
    EXPECT_EQ(releases, 0);
    EXPECT_EQ(res.get(), 42);
    EXPECT_TRUE(static_cast<bool>(res));
  }
  EXPECT_EQ(releases, 1);
  EXPECT_EQ(last_value, 42);
}

TEST(UniqueResource, ResetEmptyOnEmptyOwnerDoesNotRelease) {
  int releases = 0;
  int last_value = 0;
  {
    qcore::unique_resource<int, CountingDeleter> res(
        0, CountingDeleter{&releases, &last_value});
    res.reset(0);
    EXPECT_EQ(releases, 0);
    res.reset();
    EXPECT_EQ(releases, 0);
    EXPECT_FALSE(static_cast<bool>(res));
    EXPECT_EQ(res.get(), 0);
  }
  EXPECT_EQ(releases, 0);
}

TEST(UniqueResource, ResetOtherReleasesExactlyOnce) {
  int releases = 0;
  int last_value = 0;
  {
    qcore::unique_resource<int, CountingDeleter> res(
        42, CountingDeleter{&releases, &last_value});
    res.reset(7);
    EXPECT_EQ(releases, 1);
    EXPECT_EQ(last_value, 42);
    EXPECT_EQ(res.get(), 7);
    res.reset(9);
    EXPECT_EQ(releases, 2);
    EXPECT_EQ(last_value, 7);
    EXPECT_EQ(res.get(), 9);
  }
  EXPECT_EQ(releases, 3);
  EXPECT_EQ(last_value, 9);
}

}  // namespace

// A resource type with TWO empty spellings (0 and -1) and canonical
// empty -1, mirroring HANDLE's NULL / INVALID_HANDLE_VALUE pair, so
// the canonical-empty normalization is provable on every platform.
namespace resource_test {

struct FakeHandle {
  int id = -1;
  bool operator==(const FakeHandle&) const = default;
};

struct FakeHandleDeleter {
  int* releases = nullptr;
  void operator()(FakeHandle handle) const noexcept {
    if (releases != nullptr) {
      ++(*releases);
    }
    (void)handle;
  }
};

}  // namespace resource_test

namespace qcore {

template <>
struct resource_empty<resource_test::FakeHandle> {
  static resource_test::FakeHandle value() noexcept { return {-1}; }
};

template <>
struct resource_is_empty<resource_test::FakeHandle> {
  static bool check(const resource_test::FakeHandle& value) noexcept {
    return value.id == 0 || value.id == -1;
  }
};

}  // namespace qcore

namespace {

TEST(UniqueResource, CanonicalEmptyStoredForAnyEmptyInput) {
  using resource_test::FakeHandle;
  using resource_test::FakeHandleDeleter;
  int releases = 0;
  {
    // Constructed from the non-canonical empty spelling (0): reads
    // empty and get() returns the canonical empty (-1).
    const qcore::unique_resource<FakeHandle, FakeHandleDeleter> res(
        FakeHandle{0}, FakeHandleDeleter{&releases});
    EXPECT_FALSE(static_cast<bool>(res));
    EXPECT_EQ(res.get().id, -1);
  }
  EXPECT_EQ(releases, 0);
  {
    qcore::unique_resource<FakeHandle, FakeHandleDeleter> res(
        FakeHandle{5}, FakeHandleDeleter{&releases});
    EXPECT_TRUE(static_cast<bool>(res));
    // reset() with the non-canonical empty spelling releases the owned
    // value once and stores the canonical empty.
    res.reset(FakeHandle{0});
    EXPECT_EQ(releases, 1);
    EXPECT_FALSE(static_cast<bool>(res));
    EXPECT_EQ(res.get().id, -1);
    // Self-reset on the empty owner stays a no-op.
    res.reset(res.get());
    EXPECT_EQ(releases, 1);
    EXPECT_EQ(res.get().id, -1);
  }
  EXPECT_EQ(releases, 1);
}

#ifdef _WIN32
TEST(UniqueHandle, WrapsRealEventHandle) {
  qcore::unique_handle handle(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_NE(handle.get(), INVALID_HANDLE_VALUE);
  ASSERT_NE(handle.get(), nullptr);
  EXPECT_TRUE(static_cast<bool>(handle));
  // Destruction closes the handle (CloseHandle's contract); the observable
  // check here is that the wrapper held a valid handle for its lifetime.
}

TEST(UniqueHandle, InvalidHandleOwnsNothing) {
  const qcore::unique_handle handle(INVALID_HANDLE_VALUE);
  EXPECT_FALSE(static_cast<bool>(handle));
  EXPECT_EQ(handle.get(), INVALID_HANDLE_VALUE);
}

TEST(UniqueHandle, NullHandleOwnsNothing) {
  // (f): NULL is an empty value too — many Win32 APIs return NULL on
  // failure (CreateEventW, CreateJobObjectW). A NULL handle reads as
  // empty, and destroying it must not call CloseHandle on NULL (the
  // deleter itself no-ops on NULL; the observable seam here is the
  // bool/get() state, as in InvalidHandleOwnsNothing).
  // Expectation updated (v0.2.1 urgent wave): nullptr input is
  // normalized to the canonical empty INVALID_HANDLE_VALUE, so get()
  // returns INVALID_HANDLE_VALUE, not nullptr.
  const qcore::unique_handle handle(nullptr);
  EXPECT_FALSE(static_cast<bool>(handle));
  EXPECT_EQ(handle.get(), INVALID_HANDLE_VALUE);
}

TEST(UniqueHandle, ResetToNullReleasesAndEmpties) {
  // (second fix batch): reset(NULL) releases a real handle and
  // transitions to empty; reset(NULL) on an already-empty handle is a
  // no-op. The release path IS exercised here (a real event handle is
  // closed by the reset); observed through the bool/get() seam, as in
  // NullHandleOwnsNothing.
  // Expectation updated (v0.2.1 urgent wave): after reset(nullptr),
  // get() returns the canonical empty INVALID_HANDLE_VALUE (nullptr
  // is accepted as empty input and normalized on store).
  qcore::unique_handle handle(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_NE(handle.get(), INVALID_HANDLE_VALUE);
  ASSERT_NE(handle.get(), nullptr);
  EXPECT_TRUE(static_cast<bool>(handle));
  handle.reset(nullptr);
  EXPECT_FALSE(static_cast<bool>(handle));
  EXPECT_EQ(handle.get(), INVALID_HANDLE_VALUE);
  // Resetting an already-empty handle to NULL is a no-op.
  handle.reset(nullptr);
  EXPECT_FALSE(static_cast<bool>(handle));
  EXPECT_EQ(handle.get(), INVALID_HANDLE_VALUE);
}

TEST(UniqueHandle, SelfResetKeepsHandleValid) {
  // reset(get()) while owning must not close the handle: the owner
  // already holds exactly this value (self-reset double-close guard).
  qcore::unique_handle handle(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_NE(handle.get(), INVALID_HANDLE_VALUE);
  ASSERT_NE(handle.get(), nullptr);
  const HANDLE raw = handle.get();
  handle.reset(handle.get());
  EXPECT_TRUE(static_cast<bool>(handle));
  EXPECT_EQ(handle.get(), raw);
  DWORD flags = 0;
  EXPECT_TRUE(::GetHandleInformation(handle.get(), &flags) != FALSE);
  handle.reset();
  EXPECT_FALSE(static_cast<bool>(handle));
  EXPECT_EQ(handle.get(), INVALID_HANDLE_VALUE);
  // The reset() above closed the handle exactly once.
  EXPECT_TRUE(::GetHandleInformation(raw, &flags) == FALSE);
}

TEST(UniqueHandle, ResetToInvalidHandleValueEmpties) {
  qcore::unique_handle handle(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_NE(handle.get(), INVALID_HANDLE_VALUE);
  ASSERT_NE(handle.get(), nullptr);
  const HANDLE raw = handle.get();
  handle.reset(INVALID_HANDLE_VALUE);
  EXPECT_FALSE(static_cast<bool>(handle));
  EXPECT_EQ(handle.get(), INVALID_HANDLE_VALUE);
  DWORD flags = 0;
  EXPECT_TRUE(::GetHandleInformation(raw, &flags) == FALSE);
  // Resetting an already-empty handle stays a no-op.
  handle.reset(INVALID_HANDLE_VALUE);
  EXPECT_FALSE(static_cast<bool>(handle));
  EXPECT_EQ(handle.get(), INVALID_HANDLE_VALUE);
}
#endif

// BASE-02 (defect sweep Commit 3): value()/error() misuse aborts in
// EVERY build, including NDEBUG — the check is QCORE_VERIFY, not
// assert. These death tests must die under -DNDEBUG too (pre-fix,
// value() on an error dereferenced an empty optional: UB, no death).
TEST(ResultDeathTest, ValueOnErrorAborts) {
  const auto r = qcore::result<int>::err(TestError(qcore::errors::kInternal));
  EXPECT_DEATH(static_cast<void>(r.value()), "QCORE_VERIFY");
}

TEST(ResultDeathTest, TakeValueOnErrorAborts) {
  auto r = qcore::result<int>::err(TestError(qcore::errors::kInternal));
  EXPECT_DEATH(static_cast<void>(std::move(r).take_value()), "QCORE_VERIFY");
}

TEST(ResultDeathTest, ErrorOnValueAborts) {
  const auto r = qcore::result<int>::ok(7);
  EXPECT_DEATH(static_cast<void>(r.error()), "QCORE_VERIFY");
}

TEST(ResultDeathTest, VoidValueOnErrorAborts) {
  const auto r = qcore::result<void>::err(TestError(qcore::errors::kInternal));
  EXPECT_DEATH(r.value(), "QCORE_VERIFY");
}

// BASE-02 variant migration (Issue #24): T == E stays unambiguous
// because construction goes through in_place_index.
TEST(ResultVariantTest, SameTypeValueAndErrorAreDistinct) {
  const auto ok = qcore::result<qcore::error, qcore::error>::ok(
      TestError(qcore::errors::kNotFound));
  ASSERT_TRUE(ok.has_value());
  EXPECT_EQ(ok.value().code, qcore::errors::kNotFound);

  const auto err = qcore::result<qcore::error, qcore::error>::err(
      TestError(qcore::errors::kInternal));
  ASSERT_FALSE(err.has_value());
  EXPECT_EQ(err.error().code, qcore::errors::kInternal);
}

TEST(ResultVariantTest, CopyAndMovePreserveAlternative) {
  const auto ok = qcore::result<std::string>::ok("value");
  auto ok_copy = ok;
  ASSERT_TRUE(ok_copy.has_value());
  EXPECT_EQ(std::move(ok_copy).take_value(), "value");

  auto err = qcore::result<std::string>::err(
      TestError(qcore::errors::kInternal));
  const auto err_moved = std::move(err);
  ASSERT_FALSE(err_moved.has_value());
  EXPECT_EQ(err_moved.error().code, qcore::errors::kInternal);

  // Cross-alternative copy assignment replaces the held alternative.
  auto assigned = qcore::result<std::string>::ok("old");
  assigned = ok;
  ASSERT_TRUE(assigned.has_value());
  EXPECT_EQ(assigned.value(), "value");
  assigned = err_moved;
  ASSERT_FALSE(assigned.has_value());
  EXPECT_EQ(assigned.error().code, qcore::errors::kInternal);
}

TEST(ResultVariantTest, ErrorNeedNotBeDefaultConstructible) {
  struct non_default_error {
    explicit non_default_error(int c) : code(c) {}
    int code;
  };
  const auto ok = qcore::result<int, non_default_error>::ok(3);
  ASSERT_TRUE(ok.has_value());
  EXPECT_EQ(ok.value(), 3);
  const auto err = qcore::result<int, non_default_error>::err(
      non_default_error(9));
  ASSERT_FALSE(err.has_value());
  EXPECT_EQ(err.error().code, 9);
}

namespace {

// A value type whose move construction throws on demand: assigning it
// across alternatives drives the variant into valueless_by_exception.
struct throwing_move {
  static inline bool armed = false;
  throwing_move() = default;
  explicit throwing_move(int v) : value(v) {}
  throwing_move(const throwing_move& other) : value(other.value) {
    if (armed) {
      throw std::runtime_error("armed copy");
    }
  }
  throwing_move(throwing_move&& other) noexcept(false) : value(other.value) {
    if (armed) {
      throw std::runtime_error("armed move");
    }
  }
  throwing_move& operator=(const throwing_move&) = default;
  throwing_move& operator=(throwing_move&&) = default;
  ~throwing_move() = default;
  int value = 0;
};

}  // namespace

TEST(ResultVariantTest, ValuelessAfterThrowingCrossAssignAbortsOnAccess) {
  auto target = qcore::result<throwing_move>::err(
      TestError(qcore::errors::kInternal));
  auto source = qcore::result<throwing_move>::ok(throwing_move(5));
  throwing_move::armed = true;
  EXPECT_THROW(target = source, std::runtime_error);
  throwing_move::armed = false;
  // The variant is now valueless: has_value() reports false and any
  // accessor aborts via QCORE_VERIFY instead of reading garbage.
  EXPECT_FALSE(target.has_value());
  EXPECT_DEATH(static_cast<void>(target.error()), "QCORE_VERIFY");
  EXPECT_DEATH(static_cast<void>(target.value()), "QCORE_VERIFY");
}

// ---------------------------------------------------------------------------
// path_text: the one absolute-path rule (qcore::is_absolute_path_utf8)
// ---------------------------------------------------------------------------

TEST(PathText, AcceptsPosixDriveLetterAndUncForms) {
  EXPECT_TRUE(qcore::is_absolute_path_utf8("/"));
  EXPECT_TRUE(qcore::is_absolute_path_utf8("/home/user/docs/report.qdoc"));
  EXPECT_TRUE(qcore::is_absolute_path_utf8("C:\\docs\\report.qdoc"));
  EXPECT_TRUE(qcore::is_absolute_path_utf8("c:/docs/report.qdoc"));
  EXPECT_TRUE(qcore::is_absolute_path_utf8("Z:\\report.qdoc"));
  EXPECT_TRUE(qcore::is_absolute_path_utf8("\\\\server\\share\\report.qdoc"));
  EXPECT_TRUE(qcore::is_absolute_path_utf8("\\\\?\\C:\\docs\\report.qdoc"));
}

TEST(PathText, RejectsRelativeDriveRelativeAndRootedForms) {
  EXPECT_FALSE(qcore::is_absolute_path_utf8(""));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("docs/report.qdoc"));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("./report.qdoc"));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("../report.qdoc"));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("report.qdoc"));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("C:docs\\report.qdoc"));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("C:"));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("\\docs\\report.qdoc"));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("\\\\server"));
  EXPECT_FALSE(qcore::is_absolute_path_utf8("\\\\"));
}

// The behaviour change, pinned: the unified rule answers the same way on
// every platform, while std::filesystem::path::is_absolute (the rule the
// worker and the containment check used before) answers by platform. On
// Windows "/x" is a root-directory-relative path, not an absolute one; on
// POSIX a drive path is just a file name. One rule means one answer.
TEST(PathText, RootedPosixPathIsAbsoluteOnEveryPlatform) {
  EXPECT_TRUE(qcore::is_absolute_path_utf8("/x"));
  EXPECT_TRUE(qcore::is_absolute_path_utf8("C:/x"));
#ifdef _WIN32
  EXPECT_FALSE(std::filesystem::path("/x").is_absolute());
#else
  EXPECT_FALSE(std::filesystem::path("C:/x").is_absolute());
#endif
}

}  // namespace
