#include "qcore/doc/stack.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>

#include "qcore/doc/errors.hpp"
#include "qcore/verify.hpp"

namespace qcore::doc {
namespace {

// One macro step: children executed in order, undone in reverse
// order. Undo/redo are all-or-nothing (rule 47h): on a child
// failure the children already reversed are re-applied so the
// document returns to its exact prior state, then the child's
// error is returned. Restore calls rely on the command contract
// (command.hpp): a child whose undo() just succeeded redoes
// exactly, so restore is exact for contract-abiding commands; a
// restore failure is a command defect and the original child
// error is still the one returned.
class macro_command final : public command {
public:
    explicit macro_command(
        std::vector<std::unique_ptr<command>> children)
        : children_(std::move(children)) {}

    ~macro_command() override = default;
    macro_command(const macro_command&) = delete;
    macro_command& operator=(const macro_command&) = delete;
    macro_command(macro_command&&) = delete;
    macro_command& operator=(macro_command&&) = delete;

    [[nodiscard]] result<void> redo() override {
        for (std::size_t i = 0; i < children_.size(); ++i) {
            auto applied = children_[i]->redo();
            if (!applied.has_value()) {
                for (std::size_t j = i; j > 0; --j) {
                    auto restored = children_[j - 1]->undo();
                    (void)restored;
                }
                return result<void>::err(applied.error());
            }
        }
        return result<void>::ok();
    }

    [[nodiscard]] result<void> undo() override {
        for (std::size_t i = children_.size(); i > 0; --i) {
            auto reversed = children_[i - 1]->undo();
            if (!reversed.has_value()) {
                for (std::size_t j = i; j < children_.size(); ++j) {
                    auto restored = children_[j]->redo();
                    (void)restored;
                }
                return result<void>::err(reversed.error());
            }
        }
        return result<void>::ok();
    }

private:
    std::vector<std::unique_ptr<command>> children_;
};

[[nodiscard]] result<void> doc_error(int code, const char* message) {
    return result<void>::err(
        qcore::make_error(code, message, errors::kCategory));
}

}  // namespace

result<void> undo_stack::push(std::unique_ptr<command> cmd) {
    QCORE_VERIFY(!notifying_);
    if (!cmd) {
        return doc_error(errors::kDocNullCommand, "null command");
    }
    const bool was_clean = is_clean();
    auto executed = cmd->redo();
    if (!executed.has_value()) {
        return result<void>::err(executed.error());
    }
    if (macro_open_) {
        macro_children_.push_back(std::move(cmd));
        return result<void>::ok();
    }
    if (index_ == commands_.size() && !commands_.empty()) {
        command& top = *commands_.back();
        const int pushed_id = cmd->merge_id();
        if (pushed_id != command::kNoMergeId &&
            pushed_id == top.merge_id() && top.merge_with(*cmd)) {
            if (clean_index_.has_value() && *clean_index_ == index_) {
                clean_index_ = std::nullopt;
            }
            notify_clean_transition(was_clean);
            return result<void>::ok();
        }
    }
    clear_redo_tail();
    commands_.push_back(std::move(cmd));
    ++index_;
    enforce_undo_limit();
    notify_clean_transition(was_clean);
    return result<void>::ok();
}

result<void> undo_stack::undo() {
    QCORE_VERIFY(!notifying_);
    if (macro_open_) {
        return doc_error(errors::kDocMacroOpen, "macro is open");
    }
    if (index_ == 0) {
        return doc_error(errors::kDocNothingToUndo, "nothing to undo");
    }
    const bool was_clean = is_clean();
    auto reversed = commands_[index_ - 1]->undo();
    if (!reversed.has_value()) {
        return result<void>::err(reversed.error());
    }
    --index_;
    notify_clean_transition(was_clean);
    return result<void>::ok();
}

result<void> undo_stack::redo() {
    QCORE_VERIFY(!notifying_);
    if (macro_open_) {
        return doc_error(errors::kDocMacroOpen, "macro is open");
    }
    if (index_ == commands_.size()) {
        return doc_error(errors::kDocNothingToRedo, "nothing to redo");
    }
    const bool was_clean = is_clean();
    auto applied = commands_[index_]->redo();
    if (!applied.has_value()) {
        return result<void>::err(applied.error());
    }
    ++index_;
    notify_clean_transition(was_clean);
    return result<void>::ok();
}

bool undo_stack::can_undo() const noexcept {
    return index_ > 0;
}

bool undo_stack::can_redo() const noexcept {
    return index_ < commands_.size();
}

std::size_t undo_stack::index() const noexcept {
    return index_;
}

std::size_t undo_stack::count() const noexcept {
    return commands_.size();
}

result<void> undo_stack::begin_macro() {
    QCORE_VERIFY(!notifying_);
    if (macro_open_) {
        return doc_error(errors::kDocNestedMacro, "macro already open");
    }
    macro_open_ = true;
    return result<void>::ok();
}

result<void> undo_stack::end_macro() {
    QCORE_VERIFY(!notifying_);
    if (!macro_open_) {
        return doc_error(errors::kDocMacroNotOpen, "no macro is open");
    }
    macro_open_ = false;
    if (macro_children_.empty()) {
        return result<void>::ok();
    }
    const bool was_clean = is_clean();
    clear_redo_tail();
    commands_.push_back(
        std::make_unique<macro_command>(std::move(macro_children_)));
    ++index_;
    enforce_undo_limit();
    notify_clean_transition(was_clean);
    return result<void>::ok();
}

bool undo_stack::macro_open() const noexcept {
    return macro_open_;
}

void undo_stack::set_clean() {
    QCORE_VERIFY(!notifying_);
    const bool was_clean = is_clean();
    clean_index_ = index_;
    notify_clean_transition(was_clean);
}

bool undo_stack::is_clean() const noexcept {
    return clean_index_.has_value() && *clean_index_ == index_;
}

result<undo_stack::clean_listener_id> undo_stack::add_clean_listener(
    clean_listener listener) {
    if (!listener) {
        return result<clean_listener_id>::err(qcore::make_error(
            errors::kDocNullListener, "null listener", errors::kCategory));
    }
    QCORE_VERIFY(next_listener_id_ !=
                 std::numeric_limits<clean_listener_id>::max());
    const clean_listener_id id = next_listener_id_;
    ++next_listener_id_;
    listeners_.push_back(listener_entry{id, std::move(listener)});
    return result<clean_listener_id>::ok(id);
}

result<void> undo_stack::remove_clean_listener(clean_listener_id id) {
    auto it = std::find_if(listeners_.begin(), listeners_.end(),
                           [id](const listener_entry& entry) {
                               return entry.id == id;
                           });
    if (it == listeners_.end()) {
        return doc_error(errors::kDocUnknownListener, "unknown listener");
    }
    listeners_.erase(it);
    return result<void>::ok();
}

void undo_stack::set_undo_limit(std::size_t limit) {
    QCORE_VERIFY(!notifying_);
    const bool was_clean = is_clean();
    undo_limit_ = limit;
    enforce_undo_limit();
    notify_clean_transition(was_clean);
}

std::size_t undo_stack::undo_limit() const noexcept {
    return undo_limit_;
}

void undo_stack::clear() {
    QCORE_VERIFY(!notifying_);
    const bool was_clean = is_clean();
    commands_.clear();
    macro_children_.clear();
    macro_open_ = false;
    index_ = 0;
    clean_index_ = std::size_t{0};
    notify_clean_transition(was_clean);
}

void undo_stack::clear_redo_tail() {
    if (index_ >= commands_.size()) {
        return;
    }
    const auto offset = static_cast<std::ptrdiff_t>(index_);
    commands_.erase(commands_.begin() + offset, commands_.end());
    if (clean_index_.has_value() && *clean_index_ > index_) {
        clean_index_ = std::nullopt;
    }
}

void undo_stack::enforce_undo_limit() {
    if (undo_limit_ == 0) {
        return;
    }
    while (commands_.size() > undo_limit_) {
        if (index_ > 0) {
            commands_.erase(commands_.begin());
            --index_;
            if (clean_index_.has_value()) {
                if (*clean_index_ == 0) {
                    clean_index_ = std::nullopt;
                } else {
                    --(*clean_index_);
                }
            }
        } else {
            commands_.pop_back();
            if (clean_index_.has_value() &&
                *clean_index_ > commands_.size()) {
                clean_index_ = std::nullopt;
            }
        }
    }
}

void undo_stack::notify_clean_transition(bool was_clean) {
    const bool now_clean = is_clean();
    if (now_clean == was_clean) {
        return;
    }
    std::vector<clean_listener_id> ids;
    ids.reserve(listeners_.size());
    for (const listener_entry& entry : listeners_) {
        ids.push_back(entry.id);
    }
    notifying_ = true;
    for (clean_listener_id id : ids) {
        auto it = std::find_if(listeners_.begin(), listeners_.end(),
                               [id](const listener_entry& entry) {
                                   return entry.id == id;
                               });
        if (it == listeners_.end()) {
            continue;
        }
        clean_listener listener = it->listener;
        try {
            listener(now_clean);
        } catch (...) {
            continue;
        }
    }
    notifying_ = false;
}

}  // namespace qcore::doc
