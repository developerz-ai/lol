#pragma once

#include "lol/ui/style.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The run's todo list as the user sees it (10-ui § Checklist).
namespace lol::ui {

enum class CheckState : std::uint8_t { open, active, done, dropped };

// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct Check {
    std::string text{};
    CheckState state = CheckState::open;
    std::string why{};                // of a dropped one
    std::vector<std::string> waits{}; // what it needs that is still open
};

struct CheckGroup {
    std::string title{};              // the PR's; empty: items of no PR
    std::string landed{};             // `#12 merged`, when lol saw it
    std::vector<std::string> waits{}; // the PRs or items it needs that are still open
    std::vector<Check> items{};
};

// NOLINTEND(readability-redundant-member-init)

// `2 of 6 done, 1 dropped`; with nothing open `1 done, 3 dropped`: `1 of 1` would read as all of
// it.
[[nodiscard]] std::string done_of(std::size_t done, std::size_t of, std::size_t dropped);

// Every item (`whole`), or short: finished groups in one line, and from 12 lines on the later ones
// too. No group: no line.
[[nodiscard]] std::vector<std::string>
checklist(const std::vector<CheckGroup>& groups, bool whole, std::size_t width, const Style& style);

} // namespace lol::ui
