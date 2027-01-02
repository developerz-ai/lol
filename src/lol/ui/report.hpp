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
    std::string state{}; // open · waits for review · asked to merge · merged · closed
    std::string repo{};  // `owner/name` when it is not this one
    std::string url{};   // where it is, when known
    std::string title{}; // when lol opened it

    bool operator==(const PrOutcome&) const = default;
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
    std::vector<std::string> changed{};  // `src/x.cpp, src/y.cpp (+312 −40, 2 files)`
    std::vector<std::string> verified{}; // the checks that are green on the files as they are now
    std::vector<std::string> failed{};   // and the red ones: `make lint (exit 2)`
    std::vector<std::string> timings{};  // what got clearly faster or slower: `x.py 34 s → 0.2 s`
    std::vector<PrOutcome> prs{};
    std::vector<std::string> deferred{}; // what was left and why
    std::vector<std::string> plan{};     // `4 of 6 done`, then what was dropped and what is open
    std::vector<std::string> unknown{};  // what it did that nobody kept: in no number here
    bool plain = false;                  // the answer to a message: nobody walked away from it
    // In a lol that stays open: the commands that closing it ends. Empty: nothing holds the user.
    std::optional<std::vector<std::string>> running{};
};

// NOLINTEND(readability-redundant-member-init)

// ```
// unknown   what it changed in the last moments before lol was killed
// deferred  Windows console colors: no Windows CI runner yet
// plan      4 of 6 done, 1 dropped · ✗ export as CSV: the API has it · ○ as PDF
// verified  cmake --build build && ctest
// measured  python3 report.py 34 s → 0.2 s
// changed   src/tui/status.cpp, src/core/usage.cpp (+312 −40, 2 files)
// PRs       #12 merged · #13 open https://github.com/acme/shop/pull/13
// failed    make lint (exit 2)
// running   npm run dev (ends when you close lol)
// done · 1 PR merged · 1 open · 41m · $6.10 · 1.2M tok (subs 860k)
// ```
// The head is the last row, as a test runner's: however long the rest is, whether it is done, where
// the PR is and what changed stand right over the prompt. Empty sections are left out. The items of
// one share a row when they fit it, else each has its own. An item may be of several lines: what is
// told once, and under it what it is about, two columns in.
[[nodiscard]] std::vector<std::string>
render_report(const Report& report, std::size_t width, const Style& style);

// Its last row alone.
[[nodiscard]] std::string report_head(const Report& report, std::size_t width, const Style& style);

} // namespace lol::ui
