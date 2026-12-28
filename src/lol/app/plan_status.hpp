#pragma once

#include "lol/agent/brief.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/config/scrub.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/state.hpp"

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// lol keeps a plan's status.yml true itself (plan 2026/12/18/101 slice 12 § 5): the mechanical
// fields come from what the tools reported, on each PR event and judge round. The model writes
// only the prose (current_focus, works, tried_failed, deviations, next_step, a PR's split rule).
namespace lol::app {

struct PlanStatusFacts {
    std::vector<tools::TodoItem> todo{}; // main's list: an item names its slice file
    std::vector<agent::PrEntry> prs{};   // the run's PR ledger
    std::vector<std::string> evidence{}; // proof commands: `make test → exit 0`
    std::string today{};                 // YYYY-MM-DD; empty: last_updated stays
};

// The mechanical fields of `yml` brought up to `facts`; every other byte stays as it was.
// - slices[]: `{ file: 02-x.md, status, percent }` from the todo items that name the file (or its
//   stem), whole and not as a part of another's. Never back: a done slice stays done, one with no
//   item stays as it is.
// - percent: the slices' mean, a done one 100; status: not_started → in_progress → complete as they
//   move, and back to in_progress for a PR that is open.
// - prs[]: one flow map per ledger PR, matched by `number:`: state (`merged` for good), ci, head;
//   new ones appended.
// - evidence[]: each proof command once, appended.
// - last_updated: today.
[[nodiscard]] std::string with_mechanics(std::string_view yml, const PlanStatusFacts& facts);

// `make test → exit 0` for each passing bash proof (CommandLog::proofs()), as it goes into a file
// in git: environment assignments in front of the command (`GH_TOKEN=… gh pr checks`) are cut,
// and what is left goes through `scrubber`.
[[nodiscard]] std::vector<std::string> evidence_of(const std::vector<agent::ProofRecord>& proofs,
                                                   const config::Scrubber& scrubber);

// `GH_TOKEN=x env A='b c' make test` → `make test`.
[[nodiscard]] std::string_view without_env(std::string_view command);

// Reads `path`, applies with_mechanics, and replaces it atomically when that changed something.
// True when it was written. `locks` (the edit tool's) is held from the read to the rename, so an
// `edit` or `write` of the model's is never lost; a change by any other writer in between (a
// stamp that moved) makes it read again, up to 3 times.
[[nodiscard]] std::expected<bool, std::string>
update_plan_status(const std::filesystem::path& path,
                   const PlanStatusFacts& facts,
                   tools::PathLocks* locks = nullptr);

// The directory of a run's plan, the one that holds its status.yml: of the plan the run wrote
// (`dir`, from the repo root; it may lie below the plan's own, `101-x/findings`), else of the one
// its goal names, from where lol was started, as the judge reads it, or from the root. `repo`
// empty: no repo, `cwd` stands for it. nullopt without one, or when it lies outside. Looks at the
// disk.
[[nodiscard]] std::optional<std::filesystem::path> plan_dir_of(const std::filesystem::path& repo,
                                                               const std::filesystem::path& cwd,
                                                               std::string_view dir,
                                                               std::string_view goal);

// `works` and `tried_failed` of a status.yml, oldest first; empty for a plan that is over
// (`complete`, `superseded`). Models write these lists: an entry may be quoted or bare, run over
// several lines, or be a small map, and is taken as it reads.
struct LearnedLists {
    agent::Learned lists{};
    std::vector<std::string> unreadable{}; // of a list left out, why: "`works` is no list"
};

[[nodiscard]] LearnedLists learned_in(std::string_view yml);

// The same of the plan at work (plan_dir_of), empty without one. What cannot be read is logged and
// left out, and never costs the worker it is for. Reads the disk: for the blocking pool.
[[nodiscard]] agent::Learned learned_so_far(const std::filesystem::path& repo,
                                            const std::filesystem::path& cwd,
                                            std::string_view dir,
                                            std::string_view goal);

} // namespace lol::app
