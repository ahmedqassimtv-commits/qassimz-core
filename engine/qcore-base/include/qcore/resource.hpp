// qcore::resource — small RAII helpers (Phase 2 foundation slice).
//
// scope_exit runs a callable when it leaves scope (normal exit or stack
// unwinding) unless dismissed; unique_resource owns a handle-like value and
// releases it with a deleter. Both are move-only and never throw from
// their destructors: scope_exit requires a noexcept-invocable callable and
// unique_resource requires a noexcept-invocable deleter (both enforced
// with static_assert).
//
// Windows HANDLE specialization (qcore::unique_handle) lives in
// qcore/win32_handle.hpp so this header stays purely portable C++20 without
// pulling in <windows.h> (A-24).
#pragma once

#include <type_traits>
#include <utility>

namespace qcore {

// Runs a callable on destruction unless dismissed. Move-only: moving
// transfers the responsibility, and a moved-from guard does nothing.
template <typename F>
class scope_exit {
 public:
  using Callable = std::decay_t<F>;

  static_assert(std::is_nothrow_invocable_v<Callable>,
                "qcore::scope_exit callable must be noexcept-invocable");

  // Templated on purpose: F is the class template parameter, so a plain
  // F&& constructor would only accept rvalues. This forwarding-reference
  // constructor accepts lvalue and rvalue callables alike; the deduction
  // guide below recovers the decayed callable type for CTAD.
  // The requires clause keeps it from hiding the move constructor
  // (bugprone-forwarding-reference-overload, run #10).
  template <typename U>
    requires(!std::is_same_v<std::decay_t<U>, scope_exit>)
  explicit scope_exit(U&& f) noexcept(
      std::is_nothrow_constructible_v<Callable, U>)
      : func_(std::forward<U>(f)), active_(true) {}

  ~scope_exit() noexcept {
    if (active_) {
      func_();
    }
  }

  scope_exit(const scope_exit&) = delete;
  scope_exit& operator=(const scope_exit&) = delete;

  scope_exit(scope_exit&& other) noexcept(
      std::is_nothrow_move_constructible_v<Callable>)
      : func_(std::move(other.func_)), active_(other.active_) {
    other.dismiss();
  }

  scope_exit& operator=(scope_exit&& other) noexcept(
      std::is_nothrow_move_assignable_v<Callable>) {
    if (this != &other) {
      if (active_) {
        func_();
      }
      func_ = std::move(other.func_);
      active_ = other.active_;
      other.dismiss();
    }
    return *this;
  }

  void dismiss() noexcept { active_ = false; }
  bool active() const noexcept { return active_; }

 private:
  Callable func_;
  bool active_;
};

template <typename U>
scope_exit(U&&) -> scope_exit<std::decay_t<U>>;

template <typename F>
using scope_guard = scope_exit<F>;

// Empty-value customization point for unique_resource: specialize
// resource_empty<R> when R's empty value is not R{} (see HANDLE below).
// The value() it returns is the CANONICAL empty: the one value an empty
// owner stores and get() returns. R must be equality-comparable with
// its empty value, and the empty value must never be a valid owned
// resource.
template <typename R>
struct resource_empty {
  static R value() noexcept { return R{}; }
};

// Empty-value predicate for unique_resource: specialize
// resource_is_empty<R> when more than one value counts as empty
// (HANDLE: both NULL and INVALID_HANDLE_VALUE — many Win32 APIs
// return NULL on failure, e.g. CreateEventW / CreateJobObjectW).
// The default is "equal to resource_empty<R>::value()".
template <typename R>
struct resource_is_empty {
  static bool check(const R& value) noexcept {
    return value == resource_empty<R>::value();
  }
};

// Move-only owner of a handle-like value R, released with Deleter.
// The deleter runs exactly once: on destruction, on reset() and when
// ownership moves away; release() hands the value back without releasing.
// Deleter must be default-constructible and noexcept-invocable with R.
//
// Empty semantics: the owner is empty when it holds no resource —
// operator bool is false exactly then, so `!owner` is the emptiness
// test. Empty INPUT may be any value resource_is_empty<R> accepts;
// empty STORAGE is always the canonical resource_empty<R>::value(),
// so get() on an empty owner returns that canonical value. For HANDLE
// (unique_handle): nullptr and INVALID_HANDLE_VALUE are both accepted
// as empty input and both read as !handle; get() returns
// INVALID_HANDLE_VALUE whenever the handle is empty. Never test
// emptiness by comparing get() against one specific empty spelling
// (e.g. get() == nullptr) — use operator bool.
template <typename R, typename Deleter>
class unique_resource {
 public:
  static_assert(std::is_nothrow_invocable_v<Deleter, R>,
                "qcore::unique_resource deleter must be noexcept-invocable "
                "with the resource");

  explicit unique_resource(R resource, Deleter deleter = Deleter{})
      : resource_(std::move(resource)),
        deleter_(std::move(deleter)),
        owns_(false) {
    if (resource_is_empty<R>::check(resource_)) {
      // Normalize every empty input to the canonical empty value, so
      // get() on an empty owner always returns
      // resource_empty<R>::value() (for HANDLE: INVALID_HANDLE_VALUE,
      // even when constructed from nullptr).
      resource_ = resource_empty<R>::value();
    } else {
      owns_ = true;
    }
  }

  ~unique_resource() noexcept { reset(); }

  unique_resource(const unique_resource&) = delete;
  unique_resource& operator=(const unique_resource&) = delete;

  unique_resource(unique_resource&& other) noexcept(
      std::is_nothrow_move_constructible_v<R> &&
      std::is_nothrow_move_assignable_v<R> &&
      std::is_nothrow_destructible_v<R> &&
      std::is_nothrow_move_constructible_v<Deleter>)
      : resource_(std::move(other.resource_)),
        deleter_(std::move(other.deleter_)),
        owns_(other.owns_) {
    other.release();
  }

  unique_resource& operator=(unique_resource&& other) noexcept(
      std::is_nothrow_move_assignable_v<R> &&
      std::is_nothrow_destructible_v<R> &&
      std::is_nothrow_move_assignable_v<Deleter>) {
    if (this != &other) {
      reset();
      resource_ = std::move(other.resource_);
      deleter_ = std::move(other.deleter_);
      owns_ = other.owns_;
      other.release();
    }
    return *this;
  }

  R get() const noexcept { return resource_; }

  // Hands the value back; this object stops owning it (bool becomes false).
  R release() noexcept {
    R released = resource_;
    resource_ = resource_empty<R>::value();
    owns_ = false;
    return released;
  }

  // Releases the current value (if any) and takes `value` instead.
  // reset() with no argument releases and becomes empty.
  //
  // Self-reset (reset(get()) while owning) is a NO-OP: the owner
  // already holds exactly this value, so releasing first would close
  // the resource and then re-own the closed value (double release).
  // An empty `value` (any value resource_is_empty accepts, e.g.
  // nullptr for HANDLE) is stored as the canonical empty
  // resource_empty<R>::value().
  void reset(R value = resource_empty<R>::value()) noexcept {
    if (owns_ && value == resource_) {
      return;
    }
    if (owns_) {
      deleter_(resource_);
    }
    if (resource_is_empty<R>::check(value)) {
      resource_ = resource_empty<R>::value();
      owns_ = false;
    } else {
      resource_ = std::move(value);
      owns_ = true;
    }
  }

  explicit operator bool() const noexcept { return owns_; }

 private:
  R resource_;
  Deleter deleter_;
  bool owns_;
};

}  // namespace qcore
