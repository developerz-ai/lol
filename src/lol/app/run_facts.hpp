#pragma once

#include "lol/agent/ports.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/app/check_list.hpp"
#include "lol/app/shell_prs.hpp"
#include "lol/app/so_far.hpp"
#include "lol/app/stopwatch.hpp"
#include "lol/app/tool_facts.hpp"
#include "lol/app/tree_print.hpp"
#include "lol/guards/user_work.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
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

    // A new run, or one that goes on from `from`, the PRs it had and what it did so far.
    void begin(PlanProgress from, std::vector<agent::PrEntry> prs = {}, SoFar so_far = {});

    // What it did up to now, on top of `from`, what it had done before it began here.
    [[nodiscard]] SoFar so_far(SoFar from) const;

    // The run's own PRs (09 § 4), from the pr_write, pr, bash and review-task results of all its
    // agents. The judge's evidence reads it; run_json stores it (`prs`).
    [[nodiscard]] agent::PrLedger& ledger() { return ledger_; }

    [[nodiscard]] const agent::PrLedger& ledger() const { return ledger_; }

    // A note of the agent's own (tmp/ in the repo, its scratchpad in /tmp), not part of the work.
    [[nodiscard]] bool is_scratch(const std::string& path) const;

    // The files all its agents changed by `edit` and `write`, before it last stopped too, without
    // those of is_scratch().
    [[nodiscard]] std::vector<FileChange> files() const;
    // The pages among them (on_a_page()) that are still there and that no agent looked at since
    // they changed: by `web {look}`, a browser's screenshot or a picture it made and read. What a
    // run changed before it last stopped is not among them.
    [[nodiscard]] std::vector<std::string> unseen_pages() const;
    // Its checks as the closing report tells them. One from before it last stopped, that was not
    // run again, proves nothing of the files as they are now.
    [[nodiscard]] CheckRows check_rows() const;

    // PRs its shell lines opened or merged in other repos, and what they hid of any PR, a row each.
    [[nodiscard]] std::vector<OtherPr> other_prs() const;
    [[nodiscard]] std::vector<std::string> unknown_prs() const;
    // What to ask GitHub about the PRs whose state no tool of the run told, and what it answered.
    [[nodiscard]] std::vector<ShellPrs::Question> pr_questions() const;
    // The user ran `command` themselves at the prompt.
    void user_ran(std::string_view command);
    void prs_answered(const ShellPrs::Question& question, std::string_view answer);

    // The checks all its agents ran since begin(), in order, the newest result of each.
    // How each stands to the files is as of the last look().
    [[nodiscard]] std::vector<CheckList::Check> checks() const;

    // The commands that got clearly faster or slower over its edits, a row each.
    [[nodiscard]] std::vector<std::string> timings() const;

    // The commit the run began on and what the user had changed by then, for Standing::broken_here:
    // without them it stays false.
    void began_on(std::string commit, std::shared_ptr<const guards::UserWork> theirs);

    // Reads the files checks run on. Without one no check is known to hold. Before the first call.
    void read_with(std::unique_ptr<TreeReader> trees) { reader_ = std::move(trees); }

    // Around a tool call, from the pool or a thread that may block, each for kLookBound at most:
    // when a check is on its line the files are read as it starts in `cwd`, and once it `ended`
    // with that result. One that goes on in the background ends with task_ended(), told the same.
    void starts(const std::string& agent,
                const std::string& call,
                const std::filesystem::path& cwd,
                const std::stop_token& stop);
    void ended(const std::string& agent,
               const std::string& call,
               std::string_view result,
               const std::stop_token& stop);
    void task_ended(const std::string& task, std::string result, const std::stop_token& stop);
    // The command of `agent`'s that lol calls `name` waits for a heavy slot, or was stopped there;
    // with `not_begun` false it has one.
    void queued(std::string_view agent, std::string_view name, bool not_begun);
    // agent::Toolbox::files_now(): a TreePrint of the checkout `cwd` is in, as text. From where
    // starts() is, for kLookBound at most.
    [[nodiscard]] std::string files_now(const std::filesystem::path& cwd,
                                        const std::string& since,
                                        const std::stop_token& stop) const;
    // Holds every check of the run against the files as they are now.
    void look(const std::stop_token& stop);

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

    // A call whose result has not come, or whose command goes on in the background.
    struct Pending {
        provider::ToolCall call;
        std::string agent{};
        std::string home{};        // the directory it began in
        std::uint64_t started = 0; // the how-manieth call
        std::chrono::steady_clock::time_point at{};
        std::chrono::system_clock::time_point since{}; // the same by the clock on the wall
        std::optional<std::chrono::steady_clock::time_point> over{};
        bool queues = false; // for a heavy slot: it has not begun
        std::optional<std::chrono::steady_clock::time_point> dequeued{};
        std::set<std::string> trees{}; // the checkouts it may write to
        bool beside = false;           // another one was at work in one of them meanwhile
        std::uint64_t as_of = 0;       // CheckList::Ran::as_of
        std::map<std::string, CheckList::Look> looks{}; // by the directory a check runs in
        Scripts scripts{};                              // that its line runs
    };

    void note_trees_locked(std::string_view agent,
                           const provider::ToolCall& call,
                           const provider::ToolResult& result);
    void note_checks_locked(const Pending& pending, const provider::ToolResult& result);
    // Notes who is at work in the same checkout as `fresh`.
    void meet_locked(Pending& fresh);
    // Of a copy, outside the lock: the files of each check now, beside the ones it began with.
    void look_after(Pending& pending, const std::stop_token& stop);
    // Was a file of these not as the run found it?
    [[nodiscard]] bool changed_by_run(std::span<const TreePrint> trees,
                                      const Patience& patience) const;
    [[nodiscard]] std::vector<CheckList::Check> checks_locked() const;
    // main waits for each of its calls: once it has ended, one without a result was cut off.
    // Without those that `known` has as red, which is not forgotten for a run that did not end.
    [[nodiscard]] std::vector<PastCheck> cut_off_locked(std::span<const PastCheck> known) const;

    // What the ledger learns from one finished call; outside the lock, since a merge calls out.
    std::vector<agent::PrEntry> ledger_facts_locked(const Pending& pending,
                                                    const provider::ToolResult& result);
    std::vector<agent::PrEntry> prs_acted_locked(const Pending& pending,
                                                 const provider::ToolResult& result);
    // `entry` with the agent's newest check, unless files changed since.
    agent::PrEntry with_gate_locked(std::string_view agent, agent::PrEntry entry);
    [[nodiscard]] std::string home_locked(std::string_view agent) const;
    [[nodiscard]] std::string elsewhere_locked(const Pending& pending, std::string_view to) const;
    std::optional<agent::PrEntry> reviewed(const Review& review, std::string_view report) const;
    void note_result_locked(std::string_view agent,
                            const provider::ToolCall& call,
                            const provider::ToolResult& result);
    // The call put a page before the agent's eyes.
    [[nodiscard]] bool shows_a_page(const provider::ToolCall& call) const;
    void note_file_locked(const std::string& path, bool written);
    void note_pr_locked(int number, bool merged);

    std::filesystem::path root_;
    Clock clock_;
    mutable std::mutex mutex_;
    PlanProgress plan_;
    std::vector<FileChange> files_;
    std::vector<std::string> unseen_pages_;
    std::vector<PastCheck> earlier_checks_;
    std::size_t commands_ = 0;
    bool begun_ = false;                                           // work_begun()
    std::map<std::pair<std::string, std::string>, Pending> calls_; // by agent, call id
    std::map<std::string, Pending, std::less<>> left_;             // in the background, by task id
    std::set<std::string> over_; // tasks that ended before they were in it
    std::uint64_t started_ = 0;  // calls so far
    std::uint64_t writers_ = 0;  // and those that may write
    std::unique_ptr<TreeReader> reader_;
    std::string start_commit_;
    std::shared_ptr<const guards::UserWork> theirs_;
    CheckList checks_;
    Stopwatch stopwatch_;
    std::set<std::string> trees_;
    // The latest check (a test, a build, a gate) an agent ran and gave to no PR yet, by agent.
    std::map<std::string, std::string, std::less<>> gates_;
    std::map<std::string, std::string, std::less<>> homes_;  // home_locked()
    std::map<std::string, Review, std::less<>> reviews_;     // background reviewers, by name
    std::map<std::string, std::string, std::less<>> models_; // review agents' models, by name
    // A review task's PR head when it started, by agent and call id (its brief named no sha).
    std::map<std::pair<std::string, std::string>, std::string> review_heads_;
    ShellPrs shell_prs_;
    agent::PrLedger ledger_;
};

// Its checks, held against the files as they are now, on `pool`.
[[nodiscard]] boost::asio::awaitable<std::vector<CheckList::Check>>
checks_now(std::shared_ptr<RunFacts> facts, boost::asio::any_io_executor pool);

// Asks GitHub, once, how the PRs stand that the run's shell lines opened or merged without saying
// so. `home`: the run's checkout. What it does not answer stays unknown.
[[nodiscard]] boost::asio::awaitable<void>
look_at_prs(std::shared_ptr<RunFacts> facts, agent::Shell& shell, std::filesystem::path home);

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
