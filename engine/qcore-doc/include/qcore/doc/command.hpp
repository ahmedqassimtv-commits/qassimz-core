#pragma once

// qcore::doc::command -- one undoable document mutation
// (ORDER 55, Part 3, PR 5; rules 46, 47).
//
// A command is a value-like object that knows how to apply one
// mutation (redo) and reverse it exactly (undo). Commands carry no
// file I/O, no UI types and no UI text: they mutate the document
// model they were constructed with and report failure through
// qcore::result<void> (docs/ENGINE_API.md section 2).
//
// Command contract (the stack's exactness guarantees rest on it):
//   * Atomicity: if redo() or undo() returns an error, the document
//     state is exactly what it was before the call.
//   * Invertibility: undo() after a successful redo() restores the
//     exact prior state; redo() after a successful undo() reapplies
//     the exact same mutation.
//   * No exceptions: redo(), undo() and merge_with() report failure
//     through their return values and do not throw.
//   * merge_with(other) returning true means this command has
//     absorbed other: this command's redo() now has the same effect
//     as redoing both commands in order, and its undo() reverses
//     both. Returning false leaves this command unchanged.

#include "qcore/result.hpp"

namespace qcore::doc {

class command {
public:
    // merge_id() value meaning "this command never merges".
    static constexpr int kNoMergeId = 0;

    command() = default;
    virtual ~command() = default;

    command(const command&) = delete;
    command& operator=(const command&) = delete;
    command(command&&) = delete;
    command& operator=(command&&) = delete;

    // Applies the mutation. Called by undo_stack::push() before the
    // command is recorded, and by undo_stack::redo().
    [[nodiscard]] virtual result<void> redo() = 0;

    // Reverses the mutation exactly. Called by undo_stack::undo().
    [[nodiscard]] virtual result<void> undo() = 0;

    // Attempts to absorb `other` (already executed by push()) into
    // this command. The stack only calls this on the top command,
    // only when the pushed command's merge_id() equals this
    // command's merge_id() and neither is kNoMergeId, and only when
    // the stack index is at the top (no redo tail). Default: no
    // merge.
    [[nodiscard]] virtual bool merge_with(const command& other);

    // Merge grouping key. Two commands merge only when both report
    // the same nonzero id and the top command's merge_with()
    // accepts the pushed one. Default: kNoMergeId (never merges).
    [[nodiscard]] virtual int merge_id() const noexcept;
};

}  // namespace qcore::doc
