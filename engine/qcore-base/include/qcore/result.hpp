// qcore::result<T, E> — value-or-error (Phase 2 foundation slice).
//
// C++20 has no std::expected (that is C++23), so this is a hand-rolled
// equivalent: a value (std::optional<T>) plus an error (E, default
// qcore::error). Copyable when T is copyable, movable otherwise. No
// exceptions anywhere: value() on an error result is a programmer
// error and aborts via QCORE_VERIFY in every build (BASE-02) — it
// never throws and never silently reads an empty optional.
//
// E must be default-constructible (qcore::error is). Callables passed to
// and_then / transform / or_else are invoked with a const reference to the
// held value (or error), so they can read move-only values but cannot move
// out of them; they must return a value type, not a reference.
//
// Move-out (ADDITIVE, Phase 03 hardening Wave 1 — an explicit user order
// to extend this frozen Phase 02 contract): value() && and take_value()
// && move the held value out of an rvalue result. The const value()
// overloads below are UNCHANGED — every existing caller keeps its exact
// behaviour — and no existing signature changed. After moving a value out
// the result is left in a valid but moved-from state and must be discarded.
#pragma once

#include <functional>
#include <optional>
#include <type_traits>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/verify.hpp"

namespace qcore {

template <typename T, typename E = error>
class result {  // NOLINT(bugprone-exception-escape) -- MSVC STL false positive, see docs/BASE_AUDIT.md #5
 public:
  static result ok(T value) { return result(std::move(value)); }
  static result err(E error) { return result(std::move(error)); }

  bool has_value() const { return value_.has_value(); }

  const T& value() const& {
    QCORE_VERIFY(value_.has_value());
    return *value_;
  }
  const T& value() const&& {
    QCORE_VERIFY(value_.has_value());
    return *value_;
  }
  // Move the held value out as an rvalue reference (rvalue-qualified
  // only). ADDITIVE — see the file header note. This is what lets a
  // factory return result<std::unique_ptr<T>>: the caller writes
  // `std::unique_ptr<T> owned = std::move(result).value();`.
  T&& value() && {
    QCORE_VERIFY(value_.has_value());
    return std::move(*value_);
  }
  // Move the held value out by value (rvalue-qualified only). ADDITIVE —
  // see the file header note. Prefer this at factory call sites:
  // `owned = std::move(result).take_value();` — the result object itself
  // is then discarded. A take_value() call on an error result asserts in
  // debug builds, exactly like value() does.
  T take_value() && {
    QCORE_VERIFY(value_.has_value());
    return std::move(*value_);
  }

  const E& error() const& {
    QCORE_VERIFY(!value_.has_value());
    return error_;
  }
  const E& error() const&& {
    QCORE_VERIFY(!value_.has_value());
    return error_;
  }

  T value_or(T fallback) const {
    if (value_.has_value()) {
      return *value_;
    }
    return fallback;
  }

  // If this holds a value, calls f(value) and returns its result;
  // otherwise propagates this error without calling f.
  template <typename F>
  auto and_then(F&& f) const {
    using ReturnType = std::decay_t<std::invoke_result_t<F, const T&>>;
    if (value_.has_value()) {
      return std::invoke(std::forward<F>(f), *value_);
    }
    return ReturnType::err(error_);
  }

  // If this holds a value, returns ok(f(value)); otherwise propagates
  // this error without calling f. f may return void, which yields a
  // result<void, E>.
  template <typename F>
  auto transform(F&& f) const {
    using U = std::decay_t<std::invoke_result_t<F, const T&>>;
    if (value_.has_value()) {
      if constexpr (std::is_void_v<U>) {
        std::invoke(std::forward<F>(f), *value_);
        return result<void, E>::ok();
      } else {
        return result<U, E>::ok(std::invoke(std::forward<F>(f), *value_));
      }
    }
    if constexpr (std::is_void_v<U>) {
      return result<void, E>::err(error_);
    } else {
      return result<U, E>::err(error_);
    }
  }

  // If this holds a value, returns it untouched; otherwise calls
  // f(error) and returns its result.
  template <typename F>
  auto or_else(F&& f) const {
    using ReturnType = std::decay_t<std::invoke_result_t<F, const E&>>;
    if (value_.has_value()) {
      return ReturnType::ok(*value_);
    }
    return std::invoke(std::forward<F>(f), error_);
  }

 private:
  explicit result(T value) : value_(std::move(value)), error_() {}
  explicit result(E error) : value_(std::nullopt), error_(std::move(error)) {}

  std::optional<T> value_;
  E error_;
};

// result<void, E>: the same shape with no value to hold. and_then and
// transform callables take no arguments; value() returns void.
template <typename E>
class result<void, E> {
 public:
  static result ok() { return result(true); }
  static result err(E error) { return result(false, std::move(error)); }

  bool has_value() const { return has_value_; }

  void value() const& { QCORE_VERIFY(has_value_); }
  void value() const&& { QCORE_VERIFY(has_value_); }

  const E& error() const& {
    QCORE_VERIFY(!has_value_);
    return error_;
  }
  const E& error() const&& {
    QCORE_VERIFY(!has_value_);
    return error_;
  }

  template <typename F>
  auto and_then(F&& f) const {
    using ReturnType = std::decay_t<std::invoke_result_t<F>>;
    if (has_value_) {
      return std::invoke(std::forward<F>(f));
    }
    return ReturnType::err(error_);
  }

  template <typename F>
  auto transform(F&& f) const {
    using U = std::decay_t<std::invoke_result_t<F>>;
    if (has_value_) {
      if constexpr (std::is_void_v<U>) {
        std::invoke(std::forward<F>(f));
        return result<void, E>::ok();
      } else {
        return result<U, E>::ok(std::invoke(std::forward<F>(f)));
      }
    }
    if constexpr (std::is_void_v<U>) {
      return result<void, E>::err(error_);
    } else {
      return result<U, E>::err(error_);
    }
  }

  template <typename F>
  auto or_else(F&& f) const {
    using ReturnType = std::decay_t<std::invoke_result_t<F, const E&>>;
    if (has_value_) {
      return ReturnType::ok();
    }
    return std::invoke(std::forward<F>(f), error_);
  }

 private:
  explicit result(bool has_value) : has_value_(has_value), error_() {}
  result(bool has_value, E error)
      : has_value_(has_value), error_(std::move(error)) {}

  bool has_value_;
  E error_;
};

}  // namespace qcore
