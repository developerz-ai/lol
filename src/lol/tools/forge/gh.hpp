#pragma once

// The forge tools' only way out (contracts § 3b): `gh` with the user's existing login. Injected
// through Services so every forge tool runs offline in tests against recorded JSON. The runner
// also carries the session's forge state (when each head was first seen, infra re-runs done, live
// pr wait tasks), so that state lives exactly as long as the session.

#include "lol/tools/forge/ci_logs.hpp"
#include "lol/tools/forge/threads.hpp"
#include "lol/tools/process.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/value.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::forge {

struct GhOutput {
    int exit_code = 0;
    std::string out;
    config::Said err;
};

// One pr wait in flight. The coroutine holds it; the session's ForgeState holds it too and sets
// `stop` when the session ends, so a wait between calls never touches a runner that is gone. A gh
// call already in flight still uses the runner: the owner destroys the runner only after the
// executor that runs pr wait has stopped.
struct WaitHandle {
    std::string id;
    std::atomic<bool> stop = false;
    std::atomic<bool> done = false;

    // What keeps an agent waiting for this one (Reminders::expect), until let_go().
    void hold(std::shared_ptr<void> held) {
        const std::scoped_lock lock(mutex_);
        held_ = std::move(held);
    }

    void let_go() {
        std::shared_ptr<void> held; // it calls whoever waits when it goes: not under the lock
        const std::scoped_lock lock(mutex_);
        held.swap(held_);
    }

private:
    std::mutex mutex_;
    std::shared_ptr<void> held_;
};

// The looks at what one merge started on its base branch (wait.cpp).
struct MergeWatch : WaitHandle {
    std::string base; // the branch, with its repository
    std::string sha;  // the merge commit
    // Newer merges have its place: it still tells what it holds back, and ends.
    std::atomic<bool> outdone = false;
};

// A PR that waits for a person's review (review.cpp), as it stands now, for whoever shows it.
struct InReview {
    std::int64_t pr = 0;
    std::string url;
    std::string head_sha;
    std::string state; // kWaitsForReview · open · merged · closed
    std::string said;  // for the user, when main does not hear of it; else empty
};

inline constexpr std::string_view kWaitsForReview = "waits for review";

// What the next lol on this session needs to go on with those of the project.
struct ReviewsKept {
    std::vector<std::string> prs;                          // urls
    std::vector<std::pair<std::string, std::string>> told; // ForgeState::note_told
};

// The looks at a PR that waits for a person's review (review.cpp).
struct ReviewWatch : WaitHandle {
    bool of_project = true; // not of another repository the run works in, too
};

// What does not change while a session runs: the repository a directory's remote names, its
// default branch, and the gh login's role there. Read once per session and directory, never per
// poll or per call.
struct RepoInfo {
    std::string name_with_owner;
    std::string default_branch;
    std::string viewer_permission;    // ADMIN, MAINTAIN, WRITE, TRIAGE, READ
    std::vector<std::string> methods; // the merge methods it allows, our favourite first
};

class ForgeState {
public:
    ForgeState() = default;
    ForgeState(const ForgeState&) = delete;
    ForgeState& operator=(const ForgeState&) = delete;
    ForgeState(ForgeState&&) = delete;
    ForgeState& operator=(ForgeState&&) = delete;
    ~ForgeState();

    // When this session first saw this head sha on this PR (recorded on the first call): the
    // clock for "no checks registered" and "pending too long", so an old commit pushed now is not
    // stalled at once, and a second PR on the same sha starts its own clock.
    [[nodiscard]] std::chrono::system_clock::time_point first_seen(std::int64_t pr,
                                                                   const std::string& sha);

    // Since when GitHub has said at every look that it does not know whether this head can be
    // merged; nullopt once it knows. Looks 15 min apart start anew: it may have known in between.
    [[nodiscard]] std::optional<std::chrono::system_clock::time_point>
    unknown_since(std::int64_t pr, const std::string& sha, bool unknown);

    // A workflow run's failed jobs are re-run once, never twice. claim_rerun reserves the run
    // before the request, for these jobs (false: already re-run, or another call is re-running it
    // now); a request gh refused gives the claim back so a later status retries.
    struct Rerun {
        std::chrono::system_clock::time_point at;
        std::string jobs;           // what was red: "test (linux), lint"
        std::set<std::int64_t> ids; // the same as job ids: a re-run job gets a new one
    };

    [[nodiscard]] bool claim_rerun(std::int64_t run, std::string jobs, std::set<std::int64_t> ids);
    void release_rerun(std::int64_t run);
    [[nodiscard]] std::optional<Rerun> rerun_of(std::int64_t run) const;

    // What a failed job's log told: it never changes, and a wait asks again every poll.
    void note_judged(std::int64_t job, Blame blame);
    [[nodiscard]] std::optional<Blame> judged(std::int64_t job) const;

    // A PR comment shown to an agent of this session, as it read at `updated` (GitHub's
    // updatedAt), or the commits of a PR's branch that are only here: a merge is held for it once,
    // and once more when it changed. Also what is no news to the watch of a review: a thread, a
    // review, a PR's verdict. True the first time.
    bool note_told(const std::string& what, const std::string& updated);
    [[nodiscard]] bool told(const std::string& what, const std::string& updated) const;

    // The heads of a PR (by its url) whose CI failed for a reason of their own since one passed:
    // how many, with this one.
    std::size_t note_red(const std::string& pr_url, const std::string& sha);
    void note_passed(const std::string& pr_url);

    // A PR's conversation as read last, by the PR's url (a session may see more than one
    // repository); empty before the first read.
    void note_conversation(const std::string& pr_url, Conversation comments);
    [[nodiscard]] Conversation conversation(const std::string& pr_url) const;

    // The receipt (receipt.hpp) this session left in the PR's body: empty when it opened the PR
    // before any check was recorded, nullopt when it never wrote that body.
    void note_receipt(std::int64_t pr, std::string text);
    [[nodiscard]] std::optional<std::string> receipt(std::int64_t pr) const;

    // The repository facts read in this directory, if any call read them yet.
    void note_repo(const std::filesystem::path& cwd, RepoInfo info);
    [[nodiscard]] std::optional<RepoInfo> repo(const std::filesystem::path& cwd) const;

    [[nodiscard]] std::shared_ptr<WaitHandle> add_wait(std::string id);

    // This session asked for the merge of that PR (by its url), a merge queue's included.
    void note_merging(const std::string& pr_url);
    [[nodiscard]] bool merging(const std::string& pr_url) const;

    struct Landing {
        std::string sha; // the merge commit
        std::chrono::system_clock::time_point merged;
        std::chrono::system_clock::time_point seen{}; // when its watch began
    };

    // The watch of a merge into `base`; null when it has or had one there. Only the newest merge
    // there has `held`, whichever is told of first (two workers): the others let go of theirs and
    // look on, as the newer commit need not start the deploy that theirs did. At most kMostWatches
    // at once: one more ends the oldest.
    static constexpr std::ptrdiff_t kMostWatches = 3;
    [[nodiscard]] std::shared_ptr<MergeWatch>
    add_watch(std::string base, Landing landing, std::shared_ptr<void> held);
    // The merges into the branch of `watch` after its own, the newest last.
    [[nodiscard]] std::vector<Landing> newer_than(const MergeWatch& watch) const;

    // The watch of a PR (by its url) that waits for a person's review; null when it has one, or
    // kMostReviews others do.
    static constexpr std::size_t kMostReviews = 5;
    [[nodiscard]] std::shared_ptr<ReviewWatch> add_review(const std::string& pr_url,
                                                          bool of_project);
    [[nodiscard]] std::vector<std::string> in_review() const; // the urls of those watched
    // lol merges it itself.
    void end_review(const std::string& pr_url);
    [[nodiscard]] ReviewsKept reviews_kept() const;

    [[nodiscard]] std::size_t live_waits() const;
    // Tells every pr wait and watch to stop at its next wake (session end).
    void stop_waits() noexcept;

    // Injectable for tests; defaults to the system clock and 30 s → 60 s re-checks.
    std::function<std::chrono::system_clock::time_point()> now = [] {
        return std::chrono::system_clock::now();
    };
    std::chrono::milliseconds wait_first{30'000};
    std::chrono::milliseconds wait_max{60'000};
    // How long the end of a run waits for what its merge started. A CI that takes longer is watched
    // on, for whoever is still there.
    std::chrono::milliseconds merge_hold{std::chrono::minutes(20)};
    int wait_error_limit = 5; // consecutive failed re-checks before the wait wakes with the error
    // Told when a PR begins to wait for a person's review and when that is over, from any thread.
    // Empty: this lol ends with its run, and watches none.
    std::function<void(const InReview&)> on_review;
    // The project's checkout, for those looks: a worker's worktree may be gone by then.
    std::filesystem::path home;
    // People take hours, and a look costs of the hourly quota the user's own gh has, too. `first`
    // is also how long nothing new must come before main is woken: a review has many comments.
    std::chrono::milliseconds review_first{std::chrono::minutes(1)};
    std::chrono::milliseconds review_max{std::chrono::minutes(5)};
    std::chrono::hours review_most{std::chrono::days(7)};
    // GitHub's rate limits (403/429, the secondary limit): a refused call is asked again after
    // Retry-After when gh shows one, else after rate_backoff doubling each time, plus up to a
    // fifth of jitter; at most rate_retries times. `sleep` null: a timer on the caller's executor.
    std::chrono::milliseconds rate_backoff{60'000};
    int rate_retries = 3;
    std::function<boost::asio::awaitable<void>(std::chrono::milliseconds)> sleep;

private:
    mutable std::mutex mutex_;
    std::map<std::pair<std::int64_t, std::string>, std::chrono::system_clock::time_point> seen_;

    struct Unknown {
        std::chrono::system_clock::time_point since;
        std::chrono::system_clock::time_point last;
    };

    std::map<std::pair<std::int64_t, std::string>, Unknown> unknown_;
    std::map<std::int64_t, Rerun> reran_; // claimed or done: never requested a second time
    std::map<std::int64_t, Blame> judged_;
    std::map<std::string, std::string> told_;          // comment id, its updatedAt
    std::map<std::string, std::set<std::string>> red_; // by PR url: heads that failed in a row
    std::map<std::string, Conversation> conversations_;
    std::map<std::int64_t, std::string> receipts_;
    std::map<std::filesystem::path, RepoInfo> repos_; // by cwd: its remote names the repository
    std::vector<std::shared_ptr<WaitHandle>> waits_;
    std::set<std::string> merging_;                        // PR urls
    std::map<std::string, std::vector<Landing>> landings_; // by base: all watched, by `merged`
    std::vector<std::shared_ptr<MergeWatch>> watches_;     // oldest first
    std::map<std::string, std::shared_ptr<ReviewWatch>> reviews_; // by PR url
};

class GhRunner {
public:
    GhRunner() = default;
    GhRunner(const GhRunner&) = delete;
    GhRunner& operator=(const GhRunner&) = delete;
    GhRunner(GhRunner&&) = delete;
    GhRunner& operator=(GhRunner&&) = delete;
    virtual ~GhRunner() = default;

    // Runs `gh <args>` in cwd. stdin_data (when non-empty) is the request body of `gh api`.
    // A non-zero exit is NOT an error here: the caller decides; spawn failures are.
    [[nodiscard]] virtual boost::asio::awaitable<std::expected<GhOutput, std::string>>
    run(std::vector<std::string> args,
        std::string_view stdin_data,
        const std::filesystem::path& cwd) = 0;

    [[nodiscard]] ForgeState& state() noexcept { return state_; }

    // Whose keys no cut of what gh said goes through (Services::scrubber); before the first run.
    void use(std::function<const config::Scrubber*()> scrubber) { scrubber_ = std::move(scrubber); }

    [[nodiscard]] const config::Scrubber* known() const {
        return scrubber_ ? scrubber_() : nullptr;
    }

private:
    ForgeState state_;
    std::function<const config::Scrubber*()> scrubber_;
};

// GitHub refused the whole call for a rate limit (403/429, secondary limit, abuse detection); the
// wait it asks for when it names one (Retry-After), else 0. Not a call it did part of.
struct RateLimit {
    std::chrono::milliseconds retry_after{0};
};

[[nodiscard]] std::optional<RateLimit> rate_limited(const GhOutput& out);

// What lol keeps from a gh it starts: `secret_names` without gh's own tokens (GH_TOKEN,
// GITHUB_TOKEN), which it gets even where a provider's key is the same variable.
[[nodiscard]] std::vector<std::string> kept_from_gh(std::vector<std::string> secret_names);

// The real runner: `gh` on PATH via run_command (own process group, stdin /dev/null, killed on
// cancel or after the deadline). stdin_data goes through a temp file and `--input`.
class ProcessGhRunner final : public GhRunner {
public:
    // `secret_env`: the env variables that hold a provider's key, asked before each run; gh gets
    // none of kept_from_gh().
    explicit ProcessGhRunner(
        std::filesystem::path scratch_dir,
        std::function<std::vector<std::string>()> secret_env = {},
        std::chrono::milliseconds deadline = std::chrono::milliseconds(120'000),
        SpawnHooks hooks = {});
    ProcessGhRunner(const ProcessGhRunner&) = delete;
    ProcessGhRunner& operator=(const ProcessGhRunner&) = delete;
    ProcessGhRunner(ProcessGhRunner&&) = delete;
    ProcessGhRunner& operator=(ProcessGhRunner&&) = delete;
    ~ProcessGhRunner() override;

    [[nodiscard]] boost::asio::awaitable<std::expected<GhOutput, std::string>>
    run(std::vector<std::string> args,
        std::string_view stdin_data,
        const std::filesystem::path& cwd) override;

private:
    std::filesystem::path scratch_dir_;
    std::function<std::vector<std::string>()> secret_env_;
    std::chrono::milliseconds deadline_;
    SpawnHooks hooks_;
};

// "gh api graphql …" style label for errors: the first words, never the query or a body.
[[nodiscard]] std::string describe(const std::vector<std::string>& args);

// Runs gh and parses stdout as JSON. Non-zero exit → error with the stderr tail; non-JSON → error
// naming the command and an excerpt (gh printed a page, not data).
[[nodiscard]] boost::asio::awaitable<std::expected<boost::json::value, std::string>>
run_json(GhRunner& gh, std::vector<std::string> args, const std::filesystem::path& cwd);

// A partial answer (GraphQL errors beside data) is an error for whoever would conclude from what is
// missing in it: no thread list is not "no open threads", no text is not "empty".
[[nodiscard]] std::expected<void, std::string> refuse_partial(const boost::json::value& response);

// Same, keeping stdout as text (logs, URLs).
[[nodiscard]] boost::asio::awaitable<std::expected<std::string, Failed>>
run_text(GhRunner& gh, std::vector<std::string> args, const std::filesystem::path& cwd);

// The body GitHub answers `gh api <path>` with when that is text, not JSON (a job's log), as
// plain_text().
[[nodiscard]] boost::asio::awaitable<std::expected<std::string, std::string>>
run_raw(GhRunner& gh, std::string path, const std::filesystem::path& cwd);

// `raw` without escape sequences and control characters other than newline and tab: it goes to the
// terminal, the model and --json. A carriage return ends a line.
[[nodiscard]] std::string plain_text(std::string_view raw);

// The repository facts for cwd: from the session's ForgeState after the first read (one GraphQL
// call per session and directory).
[[nodiscard]] boost::asio::awaitable<std::expected<RepoInfo, std::string>>
repo_info(GhRunner& gh, const std::filesystem::path& cwd);

// The arguments of one GraphQL call about pull request `pr` of the repository in the cwd.
[[nodiscard]] std::vector<std::string> pr_query(std::string_view query, std::int64_t pr);

// The PR the tool targets: `pr` when given, else the current branch's PR (`gh pr view`).
[[nodiscard]] boost::asio::awaitable<std::expected<std::int64_t, std::string>>
resolve_pr(GhRunner& gh, std::optional<std::int64_t> pr, const std::filesystem::path& cwd);

// A branch name as one path segment of a REST URL: '/' stays, as GitHub's own endpoints read it.
[[nodiscard]] std::string url_segment(std::string_view name);

// The text of a JSON value at a path of keys, or "" (GitHub omits null branches freely).
[[nodiscard]] std::string str_at(const boost::json::value& v,
                                 std::initializer_list<std::string_view> path);
[[nodiscard]] const boost::json::value* at(const boost::json::value& v,
                                           std::initializer_list<std::string_view> path);

} // namespace lol::tools::forge
