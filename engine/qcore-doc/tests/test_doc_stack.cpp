// qcore-doc undo_stack tests (ORDER 55 Part 3 PR 5, rules 46-47).
// One or more tests per rule 47a-h; the rule letter is named in
// each test's comment. Deterministic: no wall clock, no I/O.
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "qcore/doc/command.hpp"
#include "qcore/doc/errors.hpp"
#include "qcore/doc/stack.hpp"
#include "qcore/error.hpp"
#include "qcore/verify.hpp"

namespace {

// Deterministic allocation failure for the two recording tests below.
// The global operator new is replaced (below, at global scope) so it
// throws std::bad_alloc once while this flag is armed; the stack's
// recording reservation is then the first allocation in the call, which
// is exactly the step under test.
bool g_fail_next_allocation = false;

class allocation_failure_guard {
public:
    allocation_failure_guard() { g_fail_next_allocation = true; }
    ~allocation_failure_guard() { g_fail_next_allocation = false; }
    allocation_failure_guard(const allocation_failure_guard&) = delete;
    allocation_failure_guard& operator=(const allocation_failure_guard&) =
        delete;
    allocation_failure_guard(allocation_failure_guard&&) = delete;
    allocation_failure_guard& operator=(allocation_failure_guard&&) = delete;
};

}  // namespace

void* operator new(std::size_t size) {
    if (g_fail_next_allocation) {
        g_fail_next_allocation = false;
        throw std::bad_alloc();
    }
    void* memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    return memory;
}

void* operator new[](std::size_t size) { return ::operator new(size); }

void operator delete(void* memory) noexcept { std::free(memory); }

void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

void operator delete[](void* memory) noexcept { std::free(memory); }

void operator delete[](void* memory, std::size_t) noexcept {
    std::free(memory);
}

namespace {

using qcore::doc::command;
using qcore::doc::undo_stack;
namespace errors = qcore::doc::errors;

// Test-only command failures use a test category so propagation
// tests can prove the stack returns the command's error unchanged
// rather than a qcore.doc wrapper.
constexpr int kTestRedoFailed = 9901;
constexpr int kTestUndoFailed = 9902;

// Strong wrappers so adjacent int-like parameters cannot be
// swapped by mistake (bugprone-easily-swappable-parameters).
struct merge_group {
    int id;
};

struct expected_error_code {
    int value;
};

struct model {
    std::int64_t accumulator = 0;
    std::string text;
};

class add_command final : public command {
public:
    add_command(model& target, std::int64_t delta,
                merge_group group = merge_group{command::kNoMergeId})
        : model_(target), delta_(delta), merge_id_(group.id) {}

    ~add_command() override = default;
    add_command(const add_command&) = delete;
    add_command& operator=(const add_command&) = delete;
    add_command(add_command&&) = delete;
    add_command& operator=(add_command&&) = delete;

    [[nodiscard]] qcore::result<void> redo() override {
        if (fail_redo) {
            return qcore::result<void>::err(
                qcore::make_error(kTestRedoFailed, "test redo failure", "qcore.doc.test"));
        }
        model_.accumulator += delta_;
        return qcore::result<void>::ok();
    }

    [[nodiscard]] qcore::result<void> undo() override {
        if (fail_undo) {
            return qcore::result<void>::err(
                qcore::make_error(kTestUndoFailed, "test undo failure", "qcore.doc.test"));
        }
        model_.accumulator -= delta_;
        return qcore::result<void>::ok();
    }

    [[nodiscard]] bool merge_with(const command& other) override {
        const auto* other_add = dynamic_cast<const add_command*>(&other);
        if (other_add == nullptr || &other_add->model_ != &model_) {
            return false;
        }
        delta_ += other_add->delta_;
        return true;
    }

    [[nodiscard]] int merge_id() const noexcept override {
        return merge_id_;
    }

    bool fail_redo = false;
    bool fail_undo = false;

private:
    model& model_;
    std::int64_t delta_;
    int merge_id_;
};

class append_command final : public command {
public:
    append_command(model& target, std::string payload,
                   merge_group group = merge_group{command::kNoMergeId})
        : model_(target),
          payload_(std::move(payload)),
          merge_id_(group.id) {}

    ~append_command() override = default;
    append_command(const append_command&) = delete;
    append_command& operator=(const append_command&) = delete;
    append_command(append_command&&) = delete;
    append_command& operator=(append_command&&) = delete;

    [[nodiscard]] qcore::result<void> redo() override {
        if (fail_redo) {
            return qcore::result<void>::err(
                qcore::make_error(kTestRedoFailed, "test redo failure", "qcore.doc.test"));
        }
        model_.text += payload_;
        return qcore::result<void>::ok();
    }

    [[nodiscard]] qcore::result<void> undo() override {
        if (fail_undo) {
            return qcore::result<void>::err(
                qcore::make_error(kTestUndoFailed, "test undo failure", "qcore.doc.test"));
        }
        QCORE_VERIFY(model_.text.size() >= payload_.size());
        model_.text.resize(model_.text.size() - payload_.size());
        return qcore::result<void>::ok();
    }

    [[nodiscard]] bool merge_with(const command& other) override {
        const auto* other_append =
            dynamic_cast<const append_command*>(&other);
        if (other_append == nullptr || &other_append->model_ != &model_) {
            return false;
        }
        payload_ += other_append->payload_;
        return true;
    }

    [[nodiscard]] int merge_id() const noexcept override {
        return merge_id_;
    }

    bool fail_redo = false;
    bool fail_undo = false;

private:
    model& model_;
    std::string payload_;
    int merge_id_;
};

// Records redo as the lowercase letter and undo as the uppercase
// letter, so macro child order is directly observable.
class recording_command final : public command {
public:
    recording_command(std::string& log, char letter)
        : log_(log), letter_(letter) {}

    ~recording_command() override = default;
    recording_command(const recording_command&) = delete;
    recording_command& operator=(const recording_command&) = delete;
    recording_command(recording_command&&) = delete;
    recording_command& operator=(recording_command&&) = delete;

    [[nodiscard]] qcore::result<void> redo() override {
        log_ += letter_;
        return qcore::result<void>::ok();
    }

    [[nodiscard]] qcore::result<void> undo() override {
        log_ += static_cast<char>(letter_ - 'a' + 'A');
        return qcore::result<void>::ok();
    }

private:
    std::string& log_;
    char letter_;
};

void expect_ok(const qcore::result<void>& result) {
    ASSERT_TRUE(result.has_value()) << result.error().to_string();
}

void expect_doc_error(const qcore::result<void>& result,
                      expected_error_code code) {
    ASSERT_FALSE(result.has_value());
    EXPECT_TRUE(result.error().category == "qcore.doc");
    EXPECT_EQ(result.error().code, code.value);
}

void expect_test_error(const qcore::result<void>& result,
                       expected_error_code code) {
    ASSERT_FALSE(result.has_value());
    EXPECT_TRUE(result.error().category == "qcore.doc.test");
    EXPECT_EQ(result.error().code, code.value);
}

void push_add(undo_stack& stack, model& target, std::int64_t delta,
              merge_group group = merge_group{command::kNoMergeId}) {
    expect_ok(
        stack.push(std::make_unique<add_command>(target, delta, group)));
}

}  // namespace

// Rule 47a: push executes redo() and records the command as top.
TEST(DocStack, PushExecutesRedoAndRecordsCommand) {
    model target;
    undo_stack stack;
    EXPECT_EQ(stack.count(), std::size_t{0});
    EXPECT_EQ(stack.index(), std::size_t{0});
    EXPECT_FALSE(stack.can_undo());
    EXPECT_FALSE(stack.can_redo());
    push_add(stack, target, 7);
    EXPECT_EQ(target.accumulator, 7);
    EXPECT_EQ(stack.count(), std::size_t{1});
    EXPECT_EQ(stack.index(), std::size_t{1});
    EXPECT_TRUE(stack.can_undo());
    EXPECT_FALSE(stack.can_redo());
}

// Rule 47a: a successful push clears the redo tail.
TEST(DocStack, PushClearsRedoTail) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1);
    push_add(stack, target, 2);
    expect_ok(stack.undo());
    ASSERT_TRUE(stack.can_redo());
    push_add(stack, target, 4);
    EXPECT_EQ(stack.count(), std::size_t{2});
    EXPECT_EQ(stack.index(), std::size_t{2});
    EXPECT_FALSE(stack.can_redo());
    expect_doc_error(stack.redo(), expected_error_code{errors::kDocNothingToRedo});
    EXPECT_EQ(target.accumulator, 5);
}

// Rule 47b: undo/redo apply the command at the index and move it.
TEST(DocStack, UndoAndRedoMoveIndexAndApplyState) {
    model target;
    undo_stack stack;
    push_add(stack, target, 10);
    push_add(stack, target, 20);
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 10);
    EXPECT_EQ(stack.index(), std::size_t{1});
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 0);
    EXPECT_EQ(stack.index(), std::size_t{0});
    expect_ok(stack.redo());
    EXPECT_EQ(target.accumulator, 10);
    expect_ok(stack.redo());
    EXPECT_EQ(target.accumulator, 30);
    EXPECT_EQ(stack.index(), std::size_t{2});
}

// Rule 47c: merge_with true + same merge_id merges into the top;
// the stack depth does not grow (the typing-a-word case).
TEST(DocStack, MergeSameIdMergesIntoTopWithoutGrowingStack) {
    model target;
    undo_stack stack;
    expect_ok(stack.push(std::make_unique<append_command>(target, "h", merge_group{1})));
    expect_ok(stack.push(std::make_unique<append_command>(target, "i", merge_group{1})));
    EXPECT_EQ(target.text, "hi");
    EXPECT_EQ(stack.count(), std::size_t{1});
    EXPECT_EQ(stack.index(), std::size_t{1});
    expect_ok(stack.undo());
    EXPECT_EQ(target.text, "");
    expect_ok(stack.redo());
    EXPECT_EQ(target.text, "hi");
}

// Rule 47c: different merge ids do not merge.
TEST(DocStack, MergeDifferentIdsDoNotMerge) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1, merge_group{1});
    push_add(stack, target, 2, merge_group{2});
    EXPECT_EQ(stack.count(), std::size_t{2});
    EXPECT_EQ(target.accumulator, 3);
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 1);
}

// Rule 47c: the kNoMergeId sentinel never merges, even when both
// commands report it and merge_with would accept.
TEST(DocStack, MergeSentinelIdNeverMerges) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1, merge_group{command::kNoMergeId});
    push_add(stack, target, 2, merge_group{command::kNoMergeId});
    EXPECT_EQ(stack.count(), std::size_t{2});
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 1);
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 0);
}

// Rule 47c: merge is only attempted at the top; with a redo tail
// present the push records a new command and clears the tail.
TEST(DocStack, MergeNotAttemptedWhenRedoTailPresent) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1, merge_group{1});
    push_add(stack, target, 10);
    expect_ok(stack.undo());
    ASSERT_TRUE(stack.can_redo());
    push_add(stack, target, 2, merge_group{1});
    EXPECT_EQ(stack.count(), std::size_t{2});
    EXPECT_EQ(stack.index(), std::size_t{2});
    EXPECT_EQ(target.accumulator, 3);
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 1);
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 0);
}

// Rule 47c/47f: merging at a clean top changes the document
// without moving the index, so the clean state is lost.
TEST(DocStack, MergeAtCleanTopLosesCleanState) {
    model target;
    undo_stack stack;
    std::vector<bool> events;
    auto listener = stack.add_clean_listener(
        [&events](bool clean) { events.push_back(clean); });
    ASSERT_TRUE(listener.has_value()) << listener.error().to_string();
    push_add(stack, target, 1, merge_group{1});
    stack.set_clean();
    ASSERT_TRUE(stack.is_clean());
    events.clear();
    push_add(stack, target, 2, merge_group{1});
    EXPECT_EQ(stack.count(), std::size_t{1});
    EXPECT_FALSE(stack.is_clean());
    ASSERT_EQ(events.size(), std::size_t{1});
    EXPECT_FALSE(events[0]);
    expect_ok(stack.undo());
    EXPECT_FALSE(stack.is_clean());
    stack.set_clean();
    EXPECT_TRUE(stack.is_clean());
}

// Rule 47d: a macro is one undo step; children undo in reverse
// order and redo in order.
TEST(DocStack, MacroIsSingleUndoStepInReverseOrder) {
    std::string log;
    undo_stack stack;
    expect_ok(stack.begin_macro());
    expect_ok(stack.push(std::make_unique<recording_command>(log, 'a')));
    expect_ok(stack.push(std::make_unique<recording_command>(log, 'b')));
    expect_ok(stack.push(std::make_unique<recording_command>(log, 'c')));
    EXPECT_EQ(stack.count(), std::size_t{0});
    expect_ok(stack.end_macro());
    EXPECT_EQ(stack.count(), std::size_t{1});
    EXPECT_EQ(stack.index(), std::size_t{1});
    EXPECT_EQ(log, "abc");
    expect_ok(stack.undo());
    EXPECT_EQ(log, "abcCBA");
    EXPECT_EQ(stack.index(), std::size_t{0});
    expect_ok(stack.redo());
    EXPECT_EQ(log, "abcCBAabc");
}

// Rule 47d: a nested macro is refused by name and the open macro
// is unaffected.
TEST(DocStack, NestedMacroRefusedAndOpenMacroUnaffected) {
    model target;
    undo_stack stack;
    expect_ok(stack.begin_macro());
    expect_doc_error(stack.begin_macro(), expected_error_code{errors::kDocNestedMacro});
    EXPECT_TRUE(stack.macro_open());
    push_add(stack, target, 3);
    expect_ok(stack.end_macro());
    EXPECT_EQ(stack.count(), std::size_t{1});
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 0);
}

// Rule 47d: end_macro without begin_macro is refused by name.
TEST(DocStack, EndMacroWithoutBeginRefused) {
    undo_stack stack;
    expect_doc_error(stack.end_macro(), expected_error_code{errors::kDocMacroNotOpen});
    EXPECT_EQ(stack.count(), std::size_t{0});
    EXPECT_FALSE(stack.macro_open());
}

// Rule 47d: an empty macro is discarded; the redo tail survives.
TEST(DocStack, EmptyMacroIsDiscardedAndKeepsRedoTail) {
    model target;
    undo_stack stack;
    push_add(stack, target, 5);
    expect_ok(stack.undo());
    ASSERT_TRUE(stack.can_redo());
    expect_ok(stack.begin_macro());
    expect_ok(stack.end_macro());
    EXPECT_EQ(stack.count(), std::size_t{1});
    EXPECT_EQ(stack.index(), std::size_t{0});
    EXPECT_TRUE(stack.can_redo());
    expect_ok(stack.redo());
    EXPECT_EQ(target.accumulator, 5);
}

// Rule 47d/47h: a child whose redo() fails inside a macro is
// refused; earlier children stay in the macro.
TEST(DocStack, MacroChildPushFailureLeavesMacroIntact) {
    model target;
    undo_stack stack;
    expect_ok(stack.begin_macro());
    push_add(stack, target, 1);
    auto failing = std::make_unique<add_command>(target, 100);
    failing->fail_redo = true;
    expect_test_error(stack.push(std::move(failing)), expected_error_code{kTestRedoFailed});
    EXPECT_TRUE(stack.macro_open());
    EXPECT_EQ(target.accumulator, 1);
    push_add(stack, target, 2);
    expect_ok(stack.end_macro());
    EXPECT_EQ(stack.count(), std::size_t{1});
    EXPECT_EQ(target.accumulator, 3);
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 0);
}

// Rule 47d: undo/redo while a macro is open are refused.
TEST(DocStack, UndoRedoDuringMacroRefused) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1);
    expect_ok(stack.begin_macro());
    expect_doc_error(stack.undo(), expected_error_code{errors::kDocMacroOpen});
    expect_doc_error(stack.redo(), expected_error_code{errors::kDocMacroOpen});
    expect_ok(stack.end_macro());
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 0);
}

// Rule 47e: a limit drop that keeps the clean state reachable
// shifts the clean index; undoing to it reports clean.
TEST(DocStack, UndoLimitDropKeepsCleanReachable) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1);
    push_add(stack, target, 2);
    stack.set_clean();
    push_add(stack, target, 4);
    push_add(stack, target, 8);
    stack.set_undo_limit(3);
    EXPECT_EQ(stack.count(), std::size_t{3});
    EXPECT_EQ(stack.index(), std::size_t{3});
    EXPECT_FALSE(stack.is_clean());
    expect_ok(stack.undo());
    expect_ok(stack.undo());
    EXPECT_EQ(stack.index(), std::size_t{1});
    EXPECT_TRUE(stack.is_clean());
    EXPECT_EQ(target.accumulator, 3);
}

// Rule 47e: a limit drop past the clean state loses it; the
// document stays dirty until the next set_clean().
TEST(DocStack, UndoLimitDropPastCleanLosesCleanUntilSetClean) {
    model target;
    undo_stack stack;
    stack.set_undo_limit(1);
    push_add(stack, target, 1);
    push_add(stack, target, 2);
    EXPECT_EQ(stack.count(), std::size_t{1});
    expect_ok(stack.undo());
    EXPECT_EQ(stack.index(), std::size_t{0});
    EXPECT_FALSE(stack.is_clean());
    stack.set_clean();
    EXPECT_TRUE(stack.is_clean());
}

// Rule 47e: limit 0 means unlimited.
TEST(DocStack, UndoLimitZeroMeansUnlimited) {
    model target;
    undo_stack stack;
    EXPECT_EQ(stack.undo_limit(), std::size_t{0});
    for (int i = 0; i < 20; ++i) {
        push_add(stack, target, 1);
    }
    EXPECT_EQ(stack.count(), std::size_t{20});
    stack.set_undo_limit(0);
    EXPECT_EQ(stack.count(), std::size_t{20});
}

// Rule 47e: set_undo_limit drops excess history immediately.
TEST(DocStack, SetUndoLimitShrinksHistoryImmediately) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1);
    push_add(stack, target, 2);
    push_add(stack, target, 4);
    stack.set_undo_limit(2);
    EXPECT_EQ(stack.undo_limit(), std::size_t{2});
    EXPECT_EQ(stack.count(), std::size_t{2});
    expect_ok(stack.undo());
    expect_ok(stack.undo());
    expect_doc_error(stack.undo(), expected_error_code{errors::kDocNothingToUndo});
    EXPECT_EQ(target.accumulator, 1);
}

// Rule 47e: with nothing applied, excess history is dropped from
// the redo tail and the clean state at index 0 survives.
TEST(DocStack, UndoLimitTailDropWhenNothingApplied) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1);
    push_add(stack, target, 2);
    expect_ok(stack.undo());
    expect_ok(stack.undo());
    ASSERT_TRUE(stack.is_clean());
    stack.set_undo_limit(1);
    EXPECT_EQ(stack.count(), std::size_t{1});
    EXPECT_EQ(stack.index(), std::size_t{0});
    EXPECT_TRUE(stack.is_clean());
    expect_ok(stack.redo());
    EXPECT_EQ(target.accumulator, 1);
    expect_doc_error(stack.redo(), expected_error_code{errors::kDocNothingToRedo});
}

// Rule 47f: clean_changed fires on every transition in order.
TEST(DocStack, CleanTransitionsFireListenerInOrder) {
    model target;
    undo_stack stack;
    std::vector<bool> events;
    auto listener = stack.add_clean_listener(
        [&events](bool clean) { events.push_back(clean); });
    ASSERT_TRUE(listener.has_value()) << listener.error().to_string();
    ASSERT_TRUE(stack.is_clean());
    push_add(stack, target, 1);
    EXPECT_FALSE(stack.is_clean());
    expect_ok(stack.undo());
    EXPECT_TRUE(stack.is_clean());
    expect_ok(stack.redo());
    EXPECT_FALSE(stack.is_clean());
    stack.set_clean();
    EXPECT_TRUE(stack.is_clean());
    stack.set_clean();
    ASSERT_EQ(events.size(), std::size_t{4});
    EXPECT_FALSE(events[0]);
    EXPECT_TRUE(events[1]);
    EXPECT_FALSE(events[2]);
    EXPECT_TRUE(events[3]);
}

// Rule 47e/47f: a push that triggers a limit drop fires
// clean_changed once, and the lost clean state does not come
// back by undoing to index 0.
TEST(DocStack, CleanChangedFiresForLimitDropDuringPush) {
    model target;
    undo_stack stack;
    std::vector<bool> events;
    auto listener = stack.add_clean_listener(
        [&events](bool clean) { events.push_back(clean); });
    ASSERT_TRUE(listener.has_value()) << listener.error().to_string();
    stack.set_undo_limit(1);
    push_add(stack, target, 1);
    push_add(stack, target, 2);
    ASSERT_EQ(events.size(), std::size_t{1});
    EXPECT_FALSE(events[0]);
    expect_ok(stack.undo());
    EXPECT_FALSE(stack.is_clean());
    EXPECT_EQ(events.size(), std::size_t{1});
    stack.set_clean();
    ASSERT_EQ(events.size(), std::size_t{2});
    EXPECT_TRUE(events[1]);
}

// Rule 47f: clear() resets to clean and fires when it was dirty.
TEST(DocStack, ClearResetsToCleanAndFiresListener) {
    model target;
    undo_stack stack;
    std::vector<bool> events;
    auto listener = stack.add_clean_listener(
        [&events](bool clean) { events.push_back(clean); });
    ASSERT_TRUE(listener.has_value()) << listener.error().to_string();
    push_add(stack, target, 1);
    events.clear();
    stack.clear();
    EXPECT_EQ(stack.count(), std::size_t{0});
    EXPECT_EQ(stack.index(), std::size_t{0});
    EXPECT_TRUE(stack.is_clean());
    ASSERT_EQ(events.size(), std::size_t{1});
    EXPECT_TRUE(events[0]);
    EXPECT_EQ(target.accumulator, 1);
}

// Rule 47f: clear() on an already-clean stack stays clean and
// does not fire.
TEST(DocStack, ClearWhenCleanDoesNotFireListener) {
    model target;
    undo_stack stack;
    std::vector<bool> events;
    auto listener = stack.add_clean_listener(
        [&events](bool clean) { events.push_back(clean); });
    ASSERT_TRUE(listener.has_value()) << listener.error().to_string();
    push_add(stack, target, 1);
    expect_ok(stack.undo());
    ASSERT_TRUE(stack.is_clean());
    events.clear();
    stack.clear();
    EXPECT_TRUE(stack.is_clean());
    EXPECT_TRUE(events.empty());
    EXPECT_FALSE(stack.can_redo());
}

// Rule 47e/47f: pushing past a clean state in the redo tail
// loses that clean state permanently.
TEST(DocStack, PushAfterUndoPastCleanLosesCleanInRedoTail) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1);
    push_add(stack, target, 2);
    stack.set_clean();
    expect_ok(stack.undo());
    push_add(stack, target, 4);
    EXPECT_FALSE(stack.is_clean());
    expect_ok(stack.undo());
    EXPECT_FALSE(stack.is_clean());
    expect_ok(stack.redo());
    EXPECT_FALSE(stack.is_clean());
    stack.set_clean();
    EXPECT_TRUE(stack.is_clean());
}

// Rule 47g: undo past the start is refused and changes nothing.
TEST(DocStack, UndoPastStartRefused) {
    model target;
    undo_stack stack;
    expect_doc_error(stack.undo(), expected_error_code{errors::kDocNothingToUndo});
    push_add(stack, target, 1);
    expect_ok(stack.undo());
    expect_doc_error(stack.undo(), expected_error_code{errors::kDocNothingToUndo});
    EXPECT_EQ(stack.index(), std::size_t{0});
    EXPECT_EQ(stack.count(), std::size_t{1});
    EXPECT_EQ(target.accumulator, 0);
    EXPECT_TRUE(stack.is_clean());
}

// Rule 47g: redo past the end is refused and changes nothing.
TEST(DocStack, RedoPastEndRefused) {
    model target;
    undo_stack stack;
    expect_doc_error(stack.redo(), expected_error_code{errors::kDocNothingToRedo});
    push_add(stack, target, 1);
    expect_doc_error(stack.redo(), expected_error_code{errors::kDocNothingToRedo});
    EXPECT_EQ(stack.index(), std::size_t{1});
    EXPECT_EQ(target.accumulator, 1);
    EXPECT_FALSE(stack.is_clean());
}

// Rule 47h: a failed undo propagates the command's error
// unchanged and the index does not move.
TEST(DocStack, FailedUndoPropagatesErrorAndKeepsIndex) {
    model target;
    undo_stack stack;
    auto cmd = std::make_unique<add_command>(target, 5);
    add_command* raw = cmd.get();
    expect_ok(stack.push(std::move(cmd)));
    raw->fail_undo = true;
    expect_test_error(stack.undo(), expected_error_code{kTestUndoFailed});
    EXPECT_EQ(stack.index(), std::size_t{1});
    EXPECT_EQ(target.accumulator, 5);
    raw->fail_undo = false;
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 0);
}

// Rule 47h: a failed redo propagates the command's error
// unchanged and the index does not move.
TEST(DocStack, FailedRedoPropagatesErrorAndKeepsIndex) {
    model target;
    undo_stack stack;
    auto cmd = std::make_unique<add_command>(target, 5);
    add_command* raw = cmd.get();
    expect_ok(stack.push(std::move(cmd)));
    expect_ok(stack.undo());
    raw->fail_redo = true;
    expect_test_error(stack.redo(), expected_error_code{kTestRedoFailed});
    EXPECT_EQ(stack.index(), std::size_t{0});
    EXPECT_EQ(target.accumulator, 0);
    raw->fail_redo = false;
    expect_ok(stack.redo());
    EXPECT_EQ(target.accumulator, 5);
}

// Rule 47a/47h: a push whose redo() fails is refused; the stack
// including the redo tail is untouched.
TEST(DocStack, FailedPushRedoRefusesPushAndKeepsRedoTail) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1);
    push_add(stack, target, 2);
    expect_ok(stack.undo());
    auto failing = std::make_unique<add_command>(target, 100);
    failing->fail_redo = true;
    expect_test_error(stack.push(std::move(failing)), expected_error_code{kTestRedoFailed});
    EXPECT_EQ(stack.count(), std::size_t{2});
    EXPECT_EQ(stack.index(), std::size_t{1});
    EXPECT_EQ(target.accumulator, 1);
    ASSERT_TRUE(stack.can_redo());
    expect_ok(stack.redo());
    EXPECT_EQ(target.accumulator, 3);
}

// Rule 47h: a macro undo that fails mid-way redoes the children
// it already undid, restoring the exact prior state; the index
// does not move.
TEST(DocStack, FailedMacroUndoRestoresChildren) {
    model target;
    undo_stack stack;
    auto middle = std::make_unique<add_command>(target, 10);
    add_command* middle_raw = middle.get();
    expect_ok(stack.begin_macro());
    push_add(stack, target, 1);
    expect_ok(stack.push(std::move(middle)));
    push_add(stack, target, 100);
    expect_ok(stack.end_macro());
    ASSERT_EQ(target.accumulator, 111);
    middle_raw->fail_undo = true;
    expect_test_error(stack.undo(), expected_error_code{kTestUndoFailed});
    EXPECT_EQ(target.accumulator, 111);
    EXPECT_EQ(stack.index(), std::size_t{1});
    middle_raw->fail_undo = false;
    expect_ok(stack.undo());
    EXPECT_EQ(target.accumulator, 0);
    EXPECT_EQ(stack.index(), std::size_t{0});
}

// Rule 47h: a macro redo that fails mid-way undoes the children
// it already redid, restoring the exact prior state.
TEST(DocStack, FailedMacroRedoRestoresChildren) {
    model target;
    undo_stack stack;
    auto middle = std::make_unique<add_command>(target, 10);
    add_command* middle_raw = middle.get();
    expect_ok(stack.begin_macro());
    push_add(stack, target, 1);
    expect_ok(stack.push(std::move(middle)));
    push_add(stack, target, 100);
    expect_ok(stack.end_macro());
    expect_ok(stack.undo());
    ASSERT_EQ(target.accumulator, 0);
    middle_raw->fail_redo = true;
    expect_test_error(stack.redo(), expected_error_code{kTestRedoFailed});
    EXPECT_EQ(target.accumulator, 0);
    EXPECT_EQ(stack.index(), std::size_t{0});
    middle_raw->fail_redo = false;
    expect_ok(stack.redo());
    EXPECT_EQ(target.accumulator, 111);
}

// Rule 47a: a null command is refused by name.
// qcore-doc defect: push() executed the command before recording it, so
// a bad_alloc in the recording step left the document changed with no
// undo entry. The slot is reserved before redo() now: the push is
// refused, the document never changes, and no history entry exists.
TEST(DocStack, PushRefusedWhenRecordingCannotAllocate) {
    undo_stack stack;
    model document;
    // The command is allocated before the failure is armed, so the first
    // allocation inside push() is the stack's recording reservation.
    auto cmd = std::make_unique<add_command>(document, 5);
    {
        allocation_failure_guard guard;
        auto pushed = stack.push(std::move(cmd));
        ASSERT_FALSE(pushed.has_value());
        EXPECT_EQ(pushed.error().code, qcore::errors::kInternal);
    }
    EXPECT_EQ(document.accumulator, 0);  // the command never ran
    EXPECT_EQ(stack.count(), 0u);
    EXPECT_FALSE(stack.can_undo());
    EXPECT_TRUE(stack.is_clean());
}

// The same failure at the macro boundary: end_macro() reserves its step
// before the macro closes, so a failed allocation leaves the macro open
// with its executed children and the call can be repeated.
TEST(DocStack, EndMacroRefusedWhenRecordingCannotAllocate) {
    undo_stack stack;
    model document;
    ASSERT_TRUE(stack.begin_macro().has_value());
    ASSERT_TRUE(
        stack.push(std::make_unique<add_command>(document, 2)).has_value());
    ASSERT_TRUE(
        stack.push(std::make_unique<add_command>(document, 3)).has_value());
    EXPECT_EQ(document.accumulator, 5);
    {
        allocation_failure_guard guard;
        auto ended = stack.end_macro();
        ASSERT_FALSE(ended.has_value());
        EXPECT_EQ(ended.error().code, qcore::errors::kInternal);
    }
    EXPECT_TRUE(stack.macro_open());
    EXPECT_EQ(stack.count(), 0u);
    ASSERT_TRUE(stack.end_macro().has_value());
    EXPECT_FALSE(stack.macro_open());
    EXPECT_EQ(stack.count(), 1u);
    ASSERT_TRUE(stack.undo().has_value());
    EXPECT_EQ(document.accumulator, 0);
}

TEST(DocStack, PushNullCommandRefused) {
    undo_stack stack;
    expect_doc_error(stack.push(nullptr), expected_error_code{errors::kDocNullCommand});
    EXPECT_EQ(stack.count(), std::size_t{0});
    EXPECT_TRUE(stack.is_clean());
}

// Rule 47f: a listener removed during a callback is not called
// again, in that round or later.
TEST(DocStack, ListenerRemovedDuringCallbackIsNotCalledAgain) {
    model target;
    undo_stack stack;
    std::vector<bool> first_events;
    std::vector<bool> second_events;
    undo_stack::clean_listener_id second_id = undo_stack::kNoListener;
    auto first = stack.add_clean_listener(
        [&stack, &first_events, &second_id](bool clean) {
            first_events.push_back(clean);
            if (second_id != undo_stack::kNoListener) {
                auto removed = stack.remove_clean_listener(second_id);
                EXPECT_TRUE(removed.has_value());
                second_id = undo_stack::kNoListener;
            }
        });
    ASSERT_TRUE(first.has_value()) << first.error().to_string();
    auto second = stack.add_clean_listener(
        [&second_events](bool clean) { second_events.push_back(clean); });
    ASSERT_TRUE(second.has_value()) << second.error().to_string();
    second_id = second.value();
    push_add(stack, target, 1);
    EXPECT_EQ(first_events.size(), std::size_t{1});
    EXPECT_TRUE(second_events.empty());
    expect_ok(stack.undo());
    EXPECT_EQ(first_events.size(), std::size_t{2});
    EXPECT_TRUE(second_events.empty());
}

// Rule 47f: a listener added during a callback is first called
// on the next transition.
TEST(DocStack, ListenerAddedDuringCallbackWaitsForNextTransition) {
    model target;
    undo_stack stack;
    std::vector<bool> late_events;
    bool added = false;
    auto first = stack.add_clean_listener(
        [&stack, &late_events, &added](bool /*clean*/) {
            if (!added) {
                added = true;
                auto late = stack.add_clean_listener(
                    [&late_events](bool clean) {
                        late_events.push_back(clean);
                    });
                EXPECT_TRUE(late.has_value());
            }
        });
    ASSERT_TRUE(first.has_value()) << first.error().to_string();
    push_add(stack, target, 1);
    EXPECT_TRUE(late_events.empty());
    expect_ok(stack.undo());
    ASSERT_EQ(late_events.size(), std::size_t{1});
    EXPECT_TRUE(late_events[0]);
}

// Rule 47f: empty and unknown listeners are refused by name.
TEST(DocStack, ListenerRegistrationErrors) {
    undo_stack stack;
    auto empty = stack.add_clean_listener(undo_stack::clean_listener{});
    ASSERT_FALSE(empty.has_value());
    EXPECT_TRUE(empty.error().category == "qcore.doc");
    EXPECT_EQ(empty.error().code, errors::kDocNullListener);
    expect_doc_error(stack.remove_clean_listener(undo_stack::kNoListener), expected_error_code{errors::kDocUnknownListener});
    auto listener = stack.add_clean_listener([](bool /*clean*/) {});
    ASSERT_TRUE(listener.has_value()) << listener.error().to_string();
    EXPECT_NE(listener.value(), undo_stack::kNoListener);
    expect_ok(stack.remove_clean_listener(listener.value()));
    expect_doc_error(stack.remove_clean_listener(listener.value()), expected_error_code{errors::kDocUnknownListener});
}

// Rule 47d/47f: set_clean during an open macro records the
// pre-macro index; recording the macro then dirties the document.
TEST(DocStack, SetCleanDuringMacroThenEndMacroDirties) {
    model target;
    undo_stack stack;
    push_add(stack, target, 1);
    expect_ok(stack.begin_macro());
    push_add(stack, target, 2);
    stack.set_clean();
    EXPECT_TRUE(stack.is_clean());
    expect_ok(stack.end_macro());
    EXPECT_EQ(stack.index(), std::size_t{2});
    EXPECT_FALSE(stack.is_clean());
    expect_ok(stack.undo());
    EXPECT_TRUE(stack.is_clean());
    EXPECT_EQ(target.accumulator, 1);
}

// Rule 46: the command defaults never merge.
TEST(DocStack, CommandDefaultsDoNotMerge) {
    model target;
    add_command probe(target, 1);
    add_command other(target, 2);
    EXPECT_EQ(probe.merge_id(), command::kNoMergeId);
    recording_command plain{target.text, 'x'};
    EXPECT_EQ(plain.merge_id(), command::kNoMergeId);
    EXPECT_FALSE(plain.merge_with(other));
    EXPECT_EQ(probe.merge_id(), 0);
}

// Rule 46: doc error codes are distinct, in 8000-8099, and carry
// the qcore.doc category.
TEST(DocStack, ErrorCodesAreDistinctAndInDocRange) {
    const std::vector<int> codes = {
        errors::kDocNothingToUndo, errors::kDocNothingToRedo,
        errors::kDocNestedMacro,   errors::kDocMacroNotOpen,
        errors::kDocJobInFlight,   errors::kDocNullCommand,
        errors::kDocNullListener,  errors::kDocUnknownListener,
        errors::kDocMacroOpen};
    for (std::size_t i = 0; i < codes.size(); ++i) {
        EXPECT_GE(codes[i], 8000);
        EXPECT_LE(codes[i], 8099);
        for (std::size_t j = i + 1; j < codes.size(); ++j) {
            EXPECT_NE(codes[i], codes[j]);
        }
        const qcore::error made =
            qcore::make_error(codes[i], "doc error", errors::kCategory);
        EXPECT_TRUE(made.category == "qcore.doc");
        EXPECT_EQ(made.code, codes[i]);
    }
    EXPECT_EQ(errors::kDocNothingToUndo, 8000);
    EXPECT_EQ(errors::kDocJobInFlight, 8004);
}
