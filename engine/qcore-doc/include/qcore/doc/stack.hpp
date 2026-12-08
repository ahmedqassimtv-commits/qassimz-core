#pragma once

// qcore::doc::undo_stack -- undo/redo history for one document
// (ORDER 55, Part 3, PR 5; rules 46, 47, 49).
//
// The stack owns executed commands and an index into them:
// index() commands are currently applied to the document,
// count() - index() commands form the redo tail. All rules below
// are rule 47a-h; each has at least one test in
// tests/test_doc_stack.cpp.
//
// Push semantics (47a): push() runs the command's redo() first and
// records the command only on success. A failed redo() refuses the
// push: the command's error is returned unchanged, the command is
// destroyed, and the stack -- including any redo tail and the
// clean state -- is untouched. A successful push clears the redo
// tail and makes the pushed command the top (index() == count()).
//
// Recording is allocation-safe: the slot the push may record is
// reserved before redo() runs, so an allocation failure refuses
// the push with kInternal ("out of memory recording the command")
// while the document and the stack are untouched. The command never
// runs without a history entry to pair with it.
//
// Undo/redo (47b, 47g, 47h): undo() calls undo() on the command
// below the index and moves the index back on success; redo()
// calls redo() on the command at the index and moves forward.
// Undo with nothing applied returns kDocNothingToUndo; redo at the
// top returns kDocNothingToRedo; both leave the stack untouched.
// A command failure propagates the command's error unchanged and
// the index does not move.
//
// Merge (47c): after a successful redo(), push() tries to merge
// the command into the top command when the index is at the top
// (no redo tail), both merge_id()s are equal and nonzero, and the
// top command's merge_with() accepts it. A merged push does not
// grow the stack (depth unchanged) and the pushed command is
// destroyed. Merging changes the document without moving the
// index, so a merge at a clean top loses the clean state (see
// Clean state) and clean_changed fires.
//
// Macros (47d): begin_macro() opens a macro; pushes while it is
// open execute immediately and collect as children instead of
// stack entries. end_macro() records the children as one undo
// step: undone in reverse order, redone in order. end_macro()
// reserves that step before it closes the macro, so an allocation
// failure returns kInternal and leaves the macro open with its
// children intact (the call can be repeated). Macros do not
// nest: begin_macro() while a macro is open returns
// kDocNestedMacro and the open macro is unaffected. end_macro()
// with no macro open returns kDocMacroNotOpen. An empty macro
// (begin + end, no children) is discarded: nothing is recorded,
// the redo tail is preserved. undo() and redo() while a macro is
// open return kDocMacroOpen. Macro undo/redo are all-or-nothing
// (47h): if a child fails mid-macro, the children already
// reversed are re-applied to restore the exact prior state, the
// child's error is returned, and the stack index does not move.
// Macros are unlabeled in PR 5: a label is presentation state for
// the document/UI layer (PR 6), not for the undo mechanism.
//
// Clean state (47e, 47f): set_clean() records the current index
// as the clean (saved) state; is_clean() is true exactly when the
// current index equals the recorded clean index. A fresh stack
// is clean at index 0. clean_changed listeners fire on every
// clean<->dirty transition in either direction, including
// transitions caused by an undo-limit drop and by clear().
//
// Undo limit (47e): set_undo_limit(n) caps count() at n; 0 means
// unlimited. When the cap is exceeded the oldest commands are
// dropped. Dropping never silently keeps a clean index that
// points into dropped history: if the clean state falls off the
// dropped end, the clean index becomes invalid, is_clean() stays
// false, and the document is dirty until the next set_clean().
// If the clean state survives the drop, its index shifts with the
// history and undoing to it reports clean again. While nothing
// is applied (index() == 0), excess redo-tail commands are
// dropped from the tail instead, so the applied history and the
// clean state at index 0 stay representable.
//
// clear() empties the stack and discards any open macro (children
// already executed stay executed; clear never undoes anything).
// After clear(), index() == 0, count() == 0 and the clean index
// is reset to 0, so is_clean() is true; clean_changed fires if
// the stack was dirty before the clear.
//
// Listeners: clean_changed listeners are std::function<void(bool)>.
// Notification iterates a snapshot of listener ids and re-checks
// the live list before each call, so a listener removed during a
// callback is not called again, and a listener added during a
// callback is first called on the next transition. Listeners may
// add/remove listeners and call const queries from a callback;
// calling a mutating stack operation from a callback is misuse
// (QCORE_VERIFY). A listener that throws does not disturb the
// stack: the exception is caught, remaining listeners are still
// notified, and the already-committed stack state stands.
//
// The stack is single-threaded: all calls for one stack happen on
// one thread (the document's thread, PR 6). No operation blocks.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "qcore/doc/command.hpp"
#include "qcore/result.hpp"

namespace qcore::doc {

class undo_stack final {
public:
    using clean_listener = std::function<void(bool)>;
    using clean_listener_id = std::uint64_t;
    // Id returned for no listener; add_clean_listener never
    // returns it on success.
    static constexpr clean_listener_id kNoListener = 0;

    undo_stack() = default;
    ~undo_stack() = default;

    undo_stack(const undo_stack&) = delete;
    undo_stack& operator=(const undo_stack&) = delete;
    undo_stack(undo_stack&&) = delete;
    undo_stack& operator=(undo_stack&&) = delete;

    // Executes `cmd` (redo()) and records it on success; see the
    // file comment for merge, macro and failure semantics.
    // A null command returns kDocNullCommand.
    [[nodiscard]] result<void> push(std::unique_ptr<command> cmd);

    [[nodiscard]] result<void> undo();
    [[nodiscard]] result<void> redo();

    // Index queries. During an open macro these still report the
    // recorded history; undo()/redo() themselves refuse with
    // kDocMacroOpen until end_macro().
    [[nodiscard]] bool can_undo() const noexcept;
    [[nodiscard]] bool can_redo() const noexcept;
    [[nodiscard]] std::size_t index() const noexcept;
    [[nodiscard]] std::size_t count() const noexcept;

    [[nodiscard]] result<void> begin_macro();
    [[nodiscard]] result<void> end_macro();
    [[nodiscard]] bool macro_open() const noexcept;

    // Records the current index as the clean state. Allowed while
    // a macro is open; recording the macro then moves the index
    // and the document becomes dirty.
    void set_clean();
    [[nodiscard]] bool is_clean() const noexcept;

    [[nodiscard]] result<clean_listener_id> add_clean_listener(
        clean_listener listener);
    [[nodiscard]] result<void> remove_clean_listener(
        clean_listener_id id);

    // Caps the history at `limit` commands (0 = unlimited) and
    // drops excess history immediately; see the file comment.
    void set_undo_limit(std::size_t limit);
    [[nodiscard]] std::size_t undo_limit() const noexcept;

    void clear();

private:
    struct listener_entry {
        clean_listener_id id = kNoListener;
        clean_listener listener;
    };

    void clear_redo_tail();
    void enforce_undo_limit();
    void notify_clean_transition(bool was_clean);

    std::vector<std::unique_ptr<command>> commands_;
    std::size_t index_ = 0;
    // Recorded clean index; std::nullopt means the clean state
    // was lost (dropped or cleared past) and the document stays
    // dirty until the next set_clean().
    std::optional<std::size_t> clean_index_ = std::size_t{0};
    std::size_t undo_limit_ = 0;
    bool macro_open_ = false;
    std::vector<std::unique_ptr<command>> macro_children_;
    std::vector<listener_entry> listeners_;
    clean_listener_id next_listener_id_ = 1;
    bool notifying_ = false;
};


#if defined(QASSIMZ_TESTING)
namespace detail {

// Visible for testing; not supported for any other use (ENGINE_API).
// Arms exactly one allocation failure for the next history reservation,
// so push() and end_macro() can be shown to refuse instead of leaving
// the document changed with no undo entry. Unarmed it does nothing and
// the production path has no branch at all.
void set_allocation_failure_for_test(bool armed);
bool fail_next_reservation_for_test();

}  // namespace detail
#endif
}  // namespace qcore::doc
