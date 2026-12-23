#pragma once

#include "lol/ui/status.hpp"
#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The end of every run (10-ui § Done report).
namespace lol::ui {

// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct PrOutcome {
    int number = 0;
    std::string state{}; // merged · open · closed
};

// NOLINTEND(readability-redundant-member-init)

// NOLINTBEGIN(readability-redundant-member-init)
struct Report {
    std::string outcome = "done"; // done · stopped: Esc · failed: <why>
    std::chrono::seconds elapsed{};
    std::uint64_t tokens = 0;
    std::uint64_t tokens_subs = 0;
    Cost cost{};
    std::vector<std::string> decided{};  // what the user was asked at the start, and the answer
    std::vector<std::string> changed{};  // `src/x.cpp, src/y.cpp (+312 −40, 9 files)`
    std::vector<std::string> verified{}; // `ctest (green)`: the commands and their result
    std::vector<PrOutcome> prs{};
    std::vector<std::string> deferred{}; // what was left and why
    std::vector<std::string> plan{};     // `4 of 6 done`, then what was dropped and what is open
    std::vector<std::string> unknown{};  // what it did that nobody kept: in no number here
};

// NOLINTEND(readability-redundant-member-init)

// ```
// done · 41 min · 1.2M tok (subs 860k) · $6.10 · 2 PRs merged
// plan      4 of 6 done · ✗ export as CSV: the API has it · ○ as PDF
// changed   src/tui/status.cpp, src/core/usage.cpp (+312 −40, 9 files)
// verified  cmake --build build && ctest (green) · lol -p smoke (exit 0)
// PRs       #12 merged · #13 merged
// deferred  Windows console colors: no Windows CI runner yet
// unknown   what it changed in the last moments before lol was killed
// ```
// Empty sections are left out; long ones wrap under their label.
[[nodiscard]] std::vector<std::string>
render_report(const Report& report, std::size_t width, const Style& style);

} // namespace lol::ui
