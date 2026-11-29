// qcore::result<T, E> — value-or-error (Phase 2 foundation slice).
//
// C++20 has no std::expected (that is C++23), so this is a hand-rolled
// equivalent: a value (std::optional<T>) plus an error (E, default
// qcore::error). Copyable when T is copyable, movable otherwise. No
// exceptions anywhere: value() asserts in debug builds when there is no
// value and never throws.
//
// E must be default-constructible (qcore::error is). Callables passed to
// and_then / transform / or_else are invoked with a const reference to the
// held value (or error), so they can read move-only values but cannot move
// out of them; they must return a value type, not a reference.
#pragma once

#include <cassert>
#include <functional>
#include <optional>
#include <type_traits>
#include <utility>

#include "qcore/error.hpp"

namespace qcore {

template <typename T, typename E = error>
class result {
 public:
  static result ok(T value) { return result(std::move(value)); }
  static result err(E error) { return result(std::move(error)); }

  bool has_value() const { return value_.has_value(); }

  const T& value() const& {
    assert(value_.has_value());
    return *value_;
  }
  const T& value() const&& {
    assert(value_.has_value());
    return *value_;
  }

  const E& error() const& {
    assert(!value_.has_value());
    return error_;
  }
  const E& error() const&& {
    assert(!value_.has_value());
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

  void value() const& { assert(has_value_); }
  void value() const&& { assert(has_value_); }

  const E& error() const& {
    assert(!has_value_);
    return error_;
  }
  const E& error() const&& {
    assert(!has_value_);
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
