// qcore::result<T, E> — value-or-error (Phase 2 foundation slice).
//
// C++20 has no std::expected (that is C++23), so this is a hand-rolled
// equivalent: a value or an error (E, default qcore::error), stored in
// a std::variant<T, E> (index 0 = value, index 1 = error). Copyable
// when T is copyable, movable otherwise. No exceptions anywhere:
// value() on an error result is a programmer error and aborts via
// QCORE_VERIFY in every build (BASE-02) — it never throws and never
// silently reads the wrong alternative.
//
// The variant storage (BASE-02 migration, Issue #24) drops the old
// requirement that E be default-constructible: only the held
// alternative is constructed. Construction goes through
// std::in_place_index, so T == E is unambiguous. Copy/move assignment
// is the variant's: assigning across alternatives destroys the old
// alternative and constructs the new one, so std::variant's
// valueless_by_exception state is reachable only if T's or E's copy/
// move construction throws during such an assignment. Every accessor
// verifies the held index first, so a valueless result aborts via
// QCORE_VERIFY exactly like other misuse — it is never read silently.
// (qcore::error's moves are noexcept, so the default E cannot reach
// that state.)
//
// Callables passed to and_then / transform / or_else are invoked with
// a const reference to the held value (or error), so they can read
// move-only values but cannot move out of them; they must return a
// value type, not a reference.
//
// Move-out (ADDITIVE, Phase 03 hardening Wave 1 — an explicit user order
// to extend this frozen Phase 02 contract): value() && and take_value()
// && move the held value out of an rvalue result. The const value()
// overloads below are UNCHANGED — every existing caller keeps its exact
// behaviour — and no existing signature changed. After moving a value out
// the result is left in a valid but moved-from state and must be discarded.
#pragma once

#include <functional>
#include <type_traits>
#include <utility>
#include <variant>

#include "qcore/error.hpp"
#include "qcore/verify.hpp"

namespace qcore {

template <typename T, typename E = error>
class result {  // NOLINT(bugprone-exception-escape) -- MSVC STL false positive, see docs/BASE_AUDIT.md #5
 public:
  static result ok(T value) {
    return result(std::in_place_index<0>, std::move(value));
  }
  static result err(E error) {
    return result(std::in_place_index<1>, std::move(error));
  }

  bool has_value() const { return storage_.index() == 0; }

  const T& value() const& {
    QCORE_VERIFY(storage_.index() == 0);
    return std::get<0>(storage_);
  }
  const T& value() const&& {
    QCORE_VERIFY(storage_.index() == 0);
    return std::get<0>(storage_);
  }
  // Move the held value out as an rvalue reference (rvalue-qualified
  // only). ADDITIVE — see the file header note. This is what lets a
  // factory return result<std::unique_ptr<T>>: the caller writes
  // `std::unique_ptr<T> owned = std::move(result).value();`.
  T&& value() && {
    QCORE_VERIFY(storage_.index() == 0);
    return std::move(std::get<0>(storage_));
  }
  // Move the held value out by value (rvalue-qualified only). ADDITIVE —
  // see the file header note. Prefer this at factory call sites:
  // `owned = std::move(result).take_value();` — the result object itself
  // is then discarded. A take_value() call on an error result aborts via
  // QCORE_VERIFY in every build, exactly like value() does.
  T take_value() && {
    QCORE_VERIFY(storage_.index() == 0);
    return std::move(std::get<0>(storage_));
  }

  const E& error() const& {
    QCORE_VERIFY(storage_.index() == 1);
    return std::get<1>(storage_);
  }
  const E& error() const&& {
    QCORE_VERIFY(storage_.index() == 1);
    return std::get<1>(storage_);
  }

  T value_or(T fallback) const {
    if (storage_.index() == 0) {
      return std::get<0>(storage_);
    }
    return fallback;
  }

  // If this holds a value, calls f(value) and returns its result;
  // otherwise propagates this error without calling f.
  template <typename F>
  auto and_then(F&& f) const {
    using ReturnType = std::decay_t<std::invoke_result_t<F, const T&>>;
    if (storage_.index() == 0) {
      return std::invoke(std::forward<F>(f), std::get<0>(storage_));
    }
    QCORE_VERIFY(storage_.index() == 1);
    return ReturnType::err(std::get<1>(storage_));
  }

  // If this holds a value, returns ok(f(value)); otherwise propagates
  // this error without calling f. f may return void, which yields a
  // result<void, E>.
  template <typename F>
  auto transform(F&& f) const {
    using U = std::decay_t<std::invoke_result_t<F, const T&>>;
    if (storage_.index() == 0) {
      if constexpr (std::is_void_v<U>) {
        std::invoke(std::forward<F>(f), std::get<0>(storage_));
        return result<void, E>::ok();
      } else {
        return result<U, E>::ok(
            std::invoke(std::forward<F>(f), std::get<0>(storage_)));
      }
    }
    QCORE_VERIFY(storage_.index() == 1);
    if constexpr (std::is_void_v<U>) {
      return result<void, E>::err(std::get<1>(storage_));
    } else {
      return result<U, E>::err(std::get<1>(storage_));
    }
  }

  // If this holds a value, returns it untouched; otherwise calls
  // f(error) and returns its result.
  template <typename F>
  auto or_else(F&& f) const {
    using ReturnType = std::decay_t<std::invoke_result_t<F, const E&>>;
    if (storage_.index() == 0) {
      return ReturnType::ok(std::get<0>(storage_));
    }
    QCORE_VERIFY(storage_.index() == 1);
    return std::invoke(std::forward<F>(f), std::get<1>(storage_));
  }

 private:
  result(std::in_place_index_t<0>, T value)
      : storage_(std::in_place_index<0>, std::move(value)) {}
  result(std::in_place_index_t<1>, E error)
      : storage_(std::in_place_index<1>, std::move(error)) {}

  std::variant<T, E> storage_;
};

// result<void, E>: the same shape with no value to hold — the value
// alternative is std::monostate. and_then and transform callables
// take no arguments; value() returns void.
template <typename E>
class result<void, E> {
 public:
  static result ok() { return result(std::in_place_index<0>); }
  static result err(E error) {
    return result(std::in_place_index<1>, std::move(error));
  }

  bool has_value() const { return storage_.index() == 0; }

  void value() const& { QCORE_VERIFY(storage_.index() == 0); }
  void value() const&& { QCORE_VERIFY(storage_.index() == 0); }

  const E& error() const& {
    QCORE_VERIFY(storage_.index() == 1);
    return std::get<1>(storage_);
  }
  const E& error() const&& {
    QCORE_VERIFY(storage_.index() == 1);
    return std::get<1>(storage_);
  }

  template <typename F>
  auto and_then(F&& f) const {
    using ReturnType = std::decay_t<std::invoke_result_t<F>>;
    if (storage_.index() == 0) {
      return std::invoke(std::forward<F>(f));
    }
    QCORE_VERIFY(storage_.index() == 1);
    return ReturnType::err(std::get<1>(storage_));
  }

  template <typename F>
  auto transform(F&& f) const {
    using U = std::decay_t<std::invoke_result_t<F>>;
    if (storage_.index() == 0) {
      if constexpr (std::is_void_v<U>) {
        std::invoke(std::forward<F>(f));
        return result<void, E>::ok();
      } else {
        return result<U, E>::ok(std::invoke(std::forward<F>(f)));
      }
    }
    QCORE_VERIFY(storage_.index() == 1);
    if constexpr (std::is_void_v<U>) {
      return result<void, E>::err(std::get<1>(storage_));
    } else {
      return result<U, E>::err(std::get<1>(storage_));
    }
  }

  template <typename F>
  auto or_else(F&& f) const {
    using ReturnType = std::decay_t<std::invoke_result_t<F, const E&>>;
    if (storage_.index() == 0) {
      return ReturnType::ok();
    }
    QCORE_VERIFY(storage_.index() == 1);
    return std::invoke(std::forward<F>(f), std::get<1>(storage_));
  }

 private:
  explicit result(std::in_place_index_t<0>)
      : storage_(std::in_place_index<0>) {}
  result(std::in_place_index_t<1>, E error)
      : storage_(std::in_place_index<1>, std::move(error)) {}

  std::variant<std::monostate, E> storage_;
};

}  // namespace qcore
