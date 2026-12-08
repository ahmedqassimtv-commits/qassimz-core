// qcore-doc rule 49 property gate (ORDER 55 Part 3 PR 5):
// a fixed-seed pseudo-random sequence of 10,000 operations
// (pushes, merges, undos, redos, macro begin/end) over an
// exactly invertible model must undo in full to the exact
// starting state hash and redo in full to the recorded final
// hash. Deterministic (rule 28): the seed is the constant
// kSeed below, the generator is splitmix64 (no wall clock, no
// platform rand), and the state hash is FNV-1a 64-bit over the
// model state (accumulator little-endian bytes, a zero
// separator byte, then the text bytes).
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "qcore/doc/command.hpp"
#include "qcore/doc/stack.hpp"
#include "qcore/verify.hpp"

namespace {

using qcore::doc::command;
using qcore::doc::undo_stack;

constexpr std::uint64_t kSeed = 0x51AB3C9D77E20419ULL;
constexpr std::size_t kSteps = 10000;

struct model {
    std::int64_t accumulator = 0;
    std::string text;
};

// splitmix64: tiny, fully specified, identical on every
// platform and compiler.
class splitmix64 {
public:
    explicit splitmix64(std::uint64_t seed) : state_(seed) {}

    [[nodiscard]] std::uint64_t next() {
        state_ += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = state_;
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31U);
    }

private:
    std::uint64_t state_;
};

[[nodiscard]] std::uint64_t hash_model(const model& target) {
    std::uint64_t hash = 14695981039346656037ULL;
    auto mix = [&hash](std::uint8_t byte) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    };
    const auto bits = static_cast<std::uint64_t>(target.accumulator);
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
        mix(static_cast<std::uint8_t>((bits >> shift) & 0xFFU));
    }
    mix(std::uint8_t{0});
    for (char ch : target.text) {
        mix(static_cast<std::uint8_t>(ch));
    }
    return hash;
}

class add_command final : public command {
public:
    add_command(model& target, std::int64_t delta)
        : model_(target), delta_(delta) {}

    ~add_command() override = default;
    add_command(const add_command&) = delete;
    add_command& operator=(const add_command&) = delete;
    add_command(add_command&&) = delete;
    add_command& operator=(add_command&&) = delete;

    [[nodiscard]] qcore::result<void> redo() override {
        model_.accumulator += delta_;
        return qcore::result<void>::ok();
    }

    [[nodiscard]] qcore::result<void> undo() override {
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

    [[nodiscard]] int merge_id() const noexcept override { return 1; }

private:
    model& model_;
    std::int64_t delta_;
};

class append_command final : public command {
public:
    append_command(model& target, std::string payload)
        : model_(target), payload_(std::move(payload)) {}

    ~append_command() override = default;
    append_command(const append_command&) = delete;
    append_command& operator=(const append_command&) = delete;
    append_command(append_command&&) = delete;
    append_command& operator=(append_command&&) = delete;

    [[nodiscard]] qcore::result<void> redo() override {
        model_.text += payload_;
        return qcore::result<void>::ok();
    }

    [[nodiscard]] qcore::result<void> undo() override {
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

    [[nodiscard]] int merge_id() const noexcept override { return 2; }

private:
    model& model_;
    std::string payload_;
};

class xor_command final : public command {
public:
    xor_command(model& target, std::int64_t mask)
        : model_(target), mask_(mask) {}

    ~xor_command() override = default;
    xor_command(const xor_command&) = delete;
    xor_command& operator=(const xor_command&) = delete;
    xor_command(xor_command&&) = delete;
    xor_command& operator=(xor_command&&) = delete;

    [[nodiscard]] qcore::result<void> redo() override {
        model_.accumulator ^= mask_;
        return qcore::result<void>::ok();
    }

    [[nodiscard]] qcore::result<void> undo() override {
        model_.accumulator ^= mask_;
        return qcore::result<void>::ok();
    }

private:
    model& model_;
    std::int64_t mask_;
};

void expect_ok(const qcore::result<void>& result) {
    ASSERT_TRUE(result.has_value()) << result.error().to_string();
}

struct sequence_outcome {
    std::uint64_t initial_hash = 0;
    std::uint64_t final_hash = 0;
    std::vector<std::uint64_t> step_hashes;
    std::size_t pushes = 0;
    std::size_t merges = 0;
    std::size_t macros = 0;
    std::size_t undos = 0;
    std::size_t redos = 0;
};

void push_random_child(undo_stack& stack, model& target,
                       splitmix64& rng, sequence_outcome& outcome) {
    const std::size_t count_before = stack.count();
    const bool in_macro = stack.macro_open();
    const std::uint64_t kind = rng.next() % 2U;
    if (kind == 0U) {
        const auto delta =
            static_cast<std::int64_t>(rng.next() % 2001U) - 1000;
        expect_ok(stack.push(std::make_unique<add_command>(target, delta)));
    } else {
        const std::size_t length = 1U + (rng.next() % 4U);
        std::string payload;
        for (std::size_t i = 0; i < length; ++i) {
            payload += static_cast<char>('a' + (rng.next() % 26U));
        }
        expect_ok(stack.push(
            std::make_unique<append_command>(target, std::move(payload))));
    }
    ++outcome.pushes;
    if (!in_macro && stack.count() == count_before) {
        ++outcome.merges;
    }
}

sequence_outcome run_sequence(undo_stack& stack, model& target,
                              std::uint64_t seed) {
    sequence_outcome outcome;
    outcome.initial_hash = hash_model(target);
    outcome.step_hashes.reserve(kSteps + 1U);
    splitmix64 rng(seed);
    for (std::size_t step = 0; step < kSteps; ++step) {
        const std::uint64_t roll = rng.next() % 100U;
        if (stack.macro_open()) {
            if (roll < 55U) {
                push_random_child(stack, target, rng, outcome);
            } else {
                expect_ok(stack.end_macro());
                ++outcome.macros;
            }
        } else if (roll < 55U) {
            push_random_child(stack, target, rng, outcome);
        } else if (roll < 65U) {
            const auto mask =
                static_cast<std::int64_t>(1U + (rng.next() % 255U));
            expect_ok(
                stack.push(std::make_unique<xor_command>(target, mask)));
            ++outcome.pushes;
        } else if (roll < 80U) {
            if (stack.can_undo()) {
                expect_ok(stack.undo());
                ++outcome.undos;
            } else {
                push_random_child(stack, target, rng, outcome);
            }
        } else if (roll < 90U) {
            if (stack.can_redo()) {
                expect_ok(stack.redo());
                ++outcome.redos;
            } else {
                push_random_child(stack, target, rng, outcome);
            }
        } else {
            expect_ok(stack.begin_macro());
        }
        outcome.step_hashes.push_back(hash_model(target));
    }
    if (stack.macro_open()) {
        expect_ok(stack.end_macro());
        ++outcome.macros;
    }
    outcome.final_hash = hash_model(target);
    return outcome;
}

}  // namespace

// Rule 49 gate: undo in full returns to the exact starting
// hash; redo in full returns to the recorded final hash.
TEST(DocStackProperty,
     TenThousandStepsUndoToInitialHashAndRedoToFinalHash) {
    model target;
    undo_stack stack;
    const sequence_outcome outcome = run_sequence(stack, target, kSeed);
    EXPECT_EQ(outcome.step_hashes.size(), kSteps);
    EXPECT_GT(outcome.pushes, std::size_t{0});
    EXPECT_GT(outcome.merges, std::size_t{0});
    EXPECT_GT(outcome.macros, std::size_t{0});
    EXPECT_GT(outcome.undos, std::size_t{0});
    EXPECT_GT(outcome.redos, std::size_t{0});
    const std::size_t final_count = stack.count();
    const std::size_t final_index = stack.index();
    EXPECT_EQ(hash_model(target), outcome.final_hash);
    while (stack.can_undo()) {
        expect_ok(stack.undo());
    }
    EXPECT_EQ(stack.index(), std::size_t{0});
    EXPECT_EQ(hash_model(target), outcome.initial_hash);
    EXPECT_EQ(target.accumulator, 0);
    EXPECT_TRUE(target.text.empty());
    while (stack.can_redo()) {
        expect_ok(stack.redo());
    }
    EXPECT_EQ(stack.count(), final_count);
    EXPECT_EQ(stack.index(), final_index);
    EXPECT_EQ(hash_model(target), outcome.final_hash);
}

// Rule 49/28: the same seed reproduces the identical step-hash
// trace on a fresh stack (no hidden nondeterminism).
TEST(DocStackProperty, SameSeedReproducesIdenticalTrace) {
    model first_target;
    undo_stack first_stack;
    const sequence_outcome first =
        run_sequence(first_stack, first_target, kSeed);
    model second_target;
    undo_stack second_stack;
    const sequence_outcome second =
        run_sequence(second_stack, second_target, kSeed);
    EXPECT_EQ(first.step_hashes, second.step_hashes);
    EXPECT_EQ(first.final_hash, second.final_hash);
    EXPECT_EQ(first_stack.count(), second_stack.count());
    EXPECT_EQ(first_target.accumulator, second_target.accumulator);
    EXPECT_EQ(first_target.text, second_target.text);
}
