#pragma once

// Process-wide collaborators of the tools, owned by the app (composition root) and injected so
// every tool runs in tests against a fake. A null pointer means "not available on this box": the
// tool says so in its result instead of pretending.

#include "lol/guards/merge_asked.hpp"
#include "lol/guards/user_work.hpp"

#include <sys/types.h>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools {

class CodeIndex;
class TaskTable;
class PathLocks;
class Reminders;
class HeavyGate;
struct HeavyWait;
class SkillSource;
class Summarizer;

namespace web {
class Http;
class SearchBackend;
} // namespace web

namespace forge {
class GhRunner;
} // namespace forge

struct BashOptions {
    std::chrono::milliseconds default_silence{120'000};
    // A shorter silence_ms is raised to this: taken for a poll interval, 1000 killed a `pip
    // install` that had not printed yet.
    std::chrono::milliseconds min_silence{10'000};
    // What silence is measured with (JobSpec::clock).
    std::function<std::chrono::steady_clock::time_point()> clock = std::chrono::steady_clock::now;
    std::chrono::milliseconds foreground_window{
        600'000}; // then moved to the background, not killed
    // The user wrote to the agent that waits for a foreground command: one that ends within this
    // still gives its result, then it moves to the background as at the window's end.
    std::chrono::milliseconds line_grace{3'000};
    // A light foreground command quiet for this long that listens on a port is a server: it moves
    // to the background at once instead of being waited for until the silence kills it.
    std::chrono::milliseconds server_check{10'000};
    // A background command that serves (Job::share_slot) and did no work for this long has built,
    // and gives its slot of the heavy queue back.
    std::chrono::milliseconds slot_idle{60'000};
    std::chrono::milliseconds fast_fail_window{1'000}; // background: checked this long for a crash
    std::chrono::milliseconds kill_grace{2'000};       // SIGTERM → this → SIGKILL
    std::chrono::milliseconds pipe_drain{2'000}; // after exit, how long a pipe holder may keep it
    std::chrono::milliseconds git_stop{600'000}; // the longest a commit or a push is read before it
    bool external_heavy = false; // `heavy` on PATH: prefix commands instead of using the ledger
    std::vector<std::string> gate_commands{}; // the repo's gate commands (CLAUDE.md "Commands")
};

// Whether a check is of the files as they are now, by what they hold.
enum class Still : std::uint8_t { holds, changed, unknown };

// One check of this run (a test, a build, the repo's gate), as lol recorded it, not as a model
// tells it. The body of a PR lol opens ends with them (contracts § 3b, the receipt).
struct CheckRecord {
    std::string command{}; // as a public page may show it: no key, no home path
    int exit = 0;
    std::chrono::milliseconds took{0};
    Still still = Still::holds;
    std::string files{}; // that changed since, or (unknown) while it ran; empty: not named
};

struct Services {
    boost::asio::any_io_executor executor{}; // where background tasks and readers run
    TaskTable& tasks;
    PathLocks& locks;
    BashOptions bash{};
    std::vector<std::string> secret_env{}; // env var names never passed to children (provider keys)
    HeavyGate* heavy = nullptr;
    // A command of `agent` waits for a slot of the heavy queue; not `waits`: it waits no more, as
    // it started, gave up its place or was cancelled. From any thread. Empty: nobody is told.
    std::function<void(
        std::string_view agent, std::string_view command, const HeavyWait& wait, bool waits)>
        on_heavy_wait{};
    SkillSource* skills = nullptr;
    Summarizer* summarizer = nullptr; // fetch's `question` pass (a cheap-model call)
    web::Http* http = nullptr;
    web::SearchBackend* search = nullptr;
    forge::GhRunner* gh = nullptr;
    CodeIndex* code_index = nullptr; // ulsp's graph behind grep's def and refs; null: lol's own
    // Every process group a tool starts, reported so a restart after lol was SIGKILLed can kill
    // what it left: on_spawn before the program runs (returns a token), on_exit with that token
    // once the group is gone. Null: nothing is reported. Neither may throw.
    std::function<std::uint64_t(pid_t pgid, std::string_view cmd)> on_spawn{};
    std::function<void(std::uint64_t token)> on_exit{};
    // What was uncommitted when the current request started; bash refuses to lose it. Asked before
    // every command, from any agent's strand.
    std::function<std::shared_ptr<const guards::UserWork>()> user_work{};
    // The live one: configured keys are secrets in a commit or PR too. Empty = none configured.
    std::function<const config::Scrubber*()> scrubber{};

    [[nodiscard]] const config::Scrubber* known() const { return scrubber ? scrubber() : nullptr; }

    // The run's checks, the newest of each command, the full gate first, held against the files as
    // they are now. Empty = nobody records them, and a PR says nothing about checks.
    std::function<boost::asio::awaitable<std::vector<CheckRecord>>()> checks{};
    // The commits of `branch` that are in this repository alone, on no remote and not in `head`
    // (its PR's), newest first, `04af8fc its subject` each. Empty when there are none or git cannot
    // tell for sure; the function too: nobody asks git.
    std::function<boost::asio::awaitable<std::vector<std::string>>(
        std::string branch, std::string head, std::filesystem::path cwd)>
        unpushed{};
    // What the user's own line lets pass for the merge of this PR (guards::merge_line).
    // Empty: nobody heard the user, and nothing may pass.
    std::function<std::optional<guards::MergeAsked>(std::int64_t pr,
                                                    const std::filesystem::path& cwd)>
        merge_asked{};
    // Where the news goes that is main's, whichever agent's call brought it. Empty: the caller's.
    std::function<std::shared_ptr<Reminders>()> main_news{};
    boost::asio::any_io_executor blocking{}; // the blocking pool (12-architecture): walks, index
                                             // builds, scans; empty = run inline on the caller
};

} // namespace lol::tools
