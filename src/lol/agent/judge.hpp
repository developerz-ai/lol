#pragma once

#include "lol/agent/ports.hpp"
#include "lol/guards/user_work.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// "Is the goal met?" after every end_turn of a judged run (docs/idea/03 § Never stops early,
// contracts § 4). The judge sees only evidence this run produced: a claim is not evidence.
namespace lol::agent {

struct Verdict {
    bool met = false;
    std::vector<std::string> gaps;
    bool progress = false;
};

// The judge's JSON, tolerant of prose or a code fence around it.
[[nodiscard]] std::expected<Verdict, std::string> parse_verdict(std::string_view text);

struct CommandRecord {
    std::string agent;
    std::string command;
    int exit_code = 0;
    std::uint64_t epoch = 0; // the change epoch when it started; an edit after it → stale
};

// Every `bash` call of the run, from every agent, with the exit code its result reported, and every
// `task` call (0 = it was not refused).
class CommandLog {
public:
    void record(CommandRecord record);
    // A file edit succeeded: commands recorded before it checked an older tree.
    void note_change();
    [[nodiscard]] std::uint64_t epoch() const;
    [[nodiscard]] std::vector<CommandRecord> last(std::size_t n) const;
    [[nodiscard]] std::size_t size() const;

private:
    mutable std::mutex mu_;
    std::vector<CommandRecord> records_;
    std::uint64_t epoch_ = 0;
};

// `exit=<n> (…)` → n, the bash tool's result head (contracts § 3); nullopt for anything else
// (a background task id, an error before the command ran).
[[nodiscard]] std::optional<int> bash_exit_code(std::string_view result);

inline constexpr std::size_t kEvidenceCommands = 40;

struct Evidence {
    std::string final_text;
    std::vector<CommandRecord> commands; // last 40
    std::string diff_stat;               // what changed since the request started, or since the
                                         // start commit when nobody knows what was there before
    std::string user_work;               // what was uncommitted before it, and what became of it
    std::string pr_states;               // `gh pr list --author @me …`, or why it is missing
    std::string status_yml;              // of a plan named in the goal
    std::vector<std::string> running;    // background commands and agents still at work
    std::uint64_t epoch = 0;             // the log's change epoch at collection
    std::uint64_t diff_hash = 0;         // of the full diff: a new attempt the stat cannot show

    [[nodiscard]] std::string render() const;
    // Over everything but the final text: talking is not progress.
    [[nodiscard]] std::uint64_t fingerprint() const;
};

// Gathers the non-transcript evidence with the harness's own shell. A failing probe is
// reported inside the evidence ("unavailable: <why>"), never dropped.
class EvidenceCollector {
public:
    // `user_work`: what was uncommitted when the request started. It is set apart from what the run
    // did.
    EvidenceCollector(Shell& shell,
                      std::filesystem::path cwd,
                      std::string start_commit,
                      guards::UserWork user_work = {})
        : shell_(shell)
        , cwd_(std::move(cwd))
        , start_commit_(std::move(start_commit))
        , user_work_(std::move(user_work)) {}

    // HEAD at run start; git's empty tree in a repo with no commit yet; empty outside a repo.
    [[nodiscard]] static boost::asio::awaitable<std::string>
    start_commit(Shell& shell, std::filesystem::path cwd);

    [[nodiscard]] boost::asio::awaitable<Evidence>
    collect(std::string final_text, const CommandLog& log, std::string_view goal);

private:
    Shell& shell_;
    std::filesystem::path cwd_;
    std::string start_commit_;
    guards::UserWork user_work_;
};

// A plan dir named in the goal (`docs/plans/…/101-x/` or a file inside it) → its status.yml.
[[nodiscard]] std::optional<std::filesystem::path> plan_status_in(std::string_view goal,
                                                                  const std::filesystem::path& cwd);

class Judge {
public:
    // `prompt` = prompts/judge.md; `model` = the judge role's model.
    Judge(Model& provider, std::string model, std::string prompt)
        : provider_(provider), model_(std::move(model)), prompt_(std::move(prompt)) {}

    [[nodiscard]] boost::asio::awaitable<std::expected<Verdict, Failure>> judge(
        std::string_view goal, const std::vector<std::string>& done_when, const Evidence& evidence);

private:
    Model& provider_;
    std::string model_;
    std::string prompt_;
};

// `Not done yet. Gaps:\n- …\nContinue.` (contracts § 4)
[[nodiscard]] std::string gaps_turn(const std::vector<std::string>& gaps);

// The escalation ladder: each judge round without progress climbs one rung; progress resets
// it; no progress after rung 4 stops the thread with what was tried.
class Ladder {
public:
    static constexpr int kRungs = 4;

    struct Climb {
        std::string turn; // the next user turn: the gaps plus the rung's instruction
        int rung = 0;     // 0 = no escalation
        bool exhausted = false;
        std::string deferred; // set when exhausted: `Deferred: …`
    };

    // `progress` = the judge said so and the evidence fingerprint changed.
    [[nodiscard]] Climb next(const Verdict& verdict, bool progress, std::string_view last_text);

    [[nodiscard]] int rung() const { return rung_; }

    [[nodiscard]] static std::string_view rung_text(int rung);

private:
    struct Attempt {
        int rung = 0;
        std::vector<std::string> gaps;
        std::string outcome; // the agent's last words at that rung
    };

    int rung_ = 0;
    std::vector<Attempt> attempts_;
};

} // namespace lol::agent
