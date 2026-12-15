#pragma once

#include "lol/embedded.hpp"

#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace lol::prompt {

// Read-only view over prompt files (`prompts/system.md`, `skills/verify/SKILL.md`, …).
// Production wraps the build-time embedded index; tests pass their own entries.
class Library {
public:
    explicit Library(std::span<const embedded::Entry> entries) : entries_(entries) {}

    // The prompts and skills compiled into the binary (contracts § 10).
    [[nodiscard]] static Library builtin() { return Library(embedded::all()); }

    [[nodiscard]] std::optional<std::string_view> get(std::string_view path) const;

    // Entries whose path starts with `prefix`, in index order.
    [[nodiscard]] std::vector<embedded::Entry> under(std::string_view prefix) const;

private:
    std::span<const embedded::Entry> entries_;
};

} // namespace lol::prompt
