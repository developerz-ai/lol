#pragma once

#include "lol/agent/ports.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/app/check_list.hpp"
#include "lol/app/tool_facts.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

// How far a run's own plan got. Stored with the run, so that a resume goes on from here.
struct PlanProgress {
    std::string dir{};           // docs/plans/…/101-x, written by this run; empty = none
    std::vector<int> open_prs{}; // opened between the plan and the build: the plan's own
    std::vector<int> merged_prs{};
    bool landed = false;      // its PRs merged, or git has it where the build starts from
    bool built = false;       // the run changed something else than its plan
    bool handed_over = false; // the build was told to start, or this run never turns into one

    bool operator==(const PlanProgress&) const = default;
};

// What a run did, for everyone who has to know how far it is: planning, plan landed, build begun,
// work begun at all.
// Only from what the tools of all its agents reported, never from what a model says. Any thread.
class RunFacts final : public agent::Observer {
public:
    // `root`: the repo, which the agents' relative paths start from.
    using Clock = std::function<std::chrono::steady_clock::time_point()>;

    explicit RunFacts(
        std::filesystem::path root, Clock clock = [] { return std::chrono::steady_clock::now(); })
        : root_(std::move(root)), clock_(std::move(clock)) {}

    // A new run, or one that goes on from `from` and the PRs it had.
    void begin(PlanProgress from, std::vector<agent::PrEntry> prs = {});

    // The run's own PRs (09 § 4), from the pr_write, pr, bash and review-task results of all its
    // agents. The judge's evidence reads it; run_json stores it (`prs`).
    [[nodiscard]] agent::PrLedger& ledger() { return ledger_; }

    [[nodiscard]] const agent::PrLedger& ledger() const { return ledger_; }

    // A note of the agent's own (tmp/ in the repo, its scratchpad in /tmp), not part of the work.
    [[nodiscard]] bool is_scratch(const std::string& path) const;

    // The checks all its agents ran since begin(), in order, the newest result of each.
    [[nodiscard]] std::vector<CheckList::Check> checks() const;

    // Worktrees it works in beside its own: the ones an agent opened with git, as the command
    // wrote their paths, and the ones main edits in.
    [[nodiscard]] std::set<std::string> trees() const;

    [[nodiscard]] PlanProgress plan() const;
    // The directory of this run's plan, once it landed.
    [[nodiscard]] std::optional<std::filesystem::path> landed_plan() const;
    // Shell commands that ended since the program started: git may know more after each.
    [[nodiscard]] std::size_t commands() const;

    // git has the plan (a run without a PR flow).
    void plan_landed();
    // True once: the plan has landed and the build has not begun.
    [[nodiscard]] bool hand_over();
    // A change of main's went through since begin(): an edit, a worker, a branch, a commit or a PR.
    [[nodiscard]] bool work_begun() const;

    void on_tool(std::string_view agent, const provider::ToolCall& call) override;
    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override;
    void on_agent(std::string_view name,
                  std::string_view role,
                  agent::AgentPhase state,
                  std::string_view model,
                  const std::vector<std::string>& files) override;
    // A background reviewer's report comes as mail.
    void on_mail(std::string_view from, std::string_view to, std::string_view text) override;

private:
    // What a review of a PR (a `task {role: "review"}` whose brief names it) is waiting for.
    struct Review {
        int pr = 0;
        std::string head_sha{}; // named in the brief; empty: the PR's head when it ended
        std::string model{};
    };

    // The latest check (a test, a build, a gate) an agent ran.
    struct Gate {
        std::string cmd{};
        int exit = 0;
        bool fresh = false; // not yet given to a PR
    };

    // A call whose result has not come.
    struct Pending {
        provider::ToolCall call;
        std::uint64_t changes = 0; // of checks_, when it started
        std::chrono::steady_clock::time_point at{};
    };

    void note_trees_locked(std::string_view agent,
                           const provider::ToolCall& call,
                           const provider::ToolResult& result);
    void note_checks_locked(std::string_view agent,
                            const Pending& pending,
                            const provider::ToolResult& result);

    // What the ledger learns from one finished call; outside the lock, since a merge calls out.
    std::vector<agent::PrEntry> ledger_facts_locked(std::string_view agent,
                                                    const provider::ToolCall& call,
                                                    const provider::ToolResult& result,
                                                    const std::vector<PrEvent>& prs);
    std::vector<PrEvent> prs_of_locked(std::string_view agent,
                                       const provider::ToolCall& call,
                                       const provider::ToolResult& result);
    std::optional<agent::PrEntry> reviewed(const Review& review, std::string_view report) const;
    void note_result_locked(std::string_view agent,
                            const provider::ToolCall& call,
                            const provider::ToolResult& result,
                            const std::vector<PrEvent>& prs);
    void note_file_locked(const std::string& path, bool written);
    void note_pr_locked(int number, bool merged);

    std::filesystem::path root_;
    Clock clock_;
    mutable std::mutex mutex_;
    PlanProgress plan_;
    std::size_t commands_ = 0;
    bool begun_ = false;                                           // work_begun()
    std::map<std::pair<std::string, std::string>, Pending> calls_; // by agent, call id
    CheckList checks_;
    std::set<std::string> trees_;
    std::map<std::string, Gate, std::less<>> gates_; // by agent
    std::map<std::string, int, std::less<>>
        branch_prs_; // opened from the branch it is on, by agent
    std::map<std::string, Review, std::less<>> reviews_;     // background reviewers, by name
    std::map<std::string, std::string, std::less<>> models_; // review agents' models, by name
    // A review task's PR head when it started, by agent and call id (its brief named no sha).
    std::map<std::pair<std::string, std::string>, std::string> review_heads_;
    agent::PrLedger ledger_;
};

// How a reviewer's report counts what it found: `findings: 3, open: 0`, `3 findings`, `no
// findings`. Unknown counts are open: a review that says nothing proves nothing.
struct ReviewCount {
    int findings = 0;
    int open = 0;
};

[[nodiscard]] ReviewCount review_count(std::string_view report);
// `#12`, `PR 12`, `pull/12` in a brief → 12; 0 when it names none.
[[nodiscard]] int pr_named(std::string_view brief);

} // namespace lol::app
