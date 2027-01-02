#pragma once

#include "lol/app/tree_change.hpp"
#include "lol/guards/guards.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a run did to the checks that grade it (09 § No gate loosening): a test skipped, a warning
// silenced, a floor lowered.
namespace lol::app {

struct Loosened {
    std::vector<guards::Loosening> rows{};
    std::vector<guards::FloorMove> floors{}; // coverage floors it moves, up or down
    std::filesystem::path top{};             // the checkout, which the files are named from
};

// What `change` loosens, its new files included, each scanned by itself; nullopt when git did not
// say what it is.
[[nodiscard]] std::optional<Loosened> loosened_by(const std::optional<TreeChange>& change);

// Files in the report: a codemod that skips a thousand tests is told in a screenful.
inline constexpr std::size_t kLoosenedShown = 40;
// Of a run that was cut short, whose reader asks first whether the work is safe.
inline constexpr std::size_t kLoosenedWhenCut = 3;
// To the judge, who asks about each file.
inline constexpr std::size_t kLoosenedJudged = 400;

// What the run's `change` loosened, a `- file:line what` row each, at most `most` and then how
// many more: not what it took in with a merge, a pull or a rebase (gate_baseline), nor what
// `before` holds, the tree's own at the start. A coverage floor counts from where the user had put
// it, committed or not. `Cannot tell what this run changed …` when git did
// not record which changes are the run's. Empty when it is nothing, or git does not answer
// (nullopt: nor did it then).
[[nodiscard]] std::string loosened_rows(const RunChange& change,
                                        const std::optional<Loosened>& before,
                                        std::size_t most = kLoosenedJudged);

// Those rows for a reader: a line for each file, the files with a check that is off first, at most
// `most` of them and then how many more. It opens with the worst in the file, then says the rest,
// each kind with the number of its places:
// `- a.test.js:5 test skipped (.skip), 3 places; 2 existing assertions changed or removed`.
[[nodiscard]] std::string by_file(std::string_view rows, std::size_t most = kLoosenedShown);

} // namespace lol::app
