#pragma once

#include "lol/provider/error.hpp"
#include "lol/provider/events.hpp"
#include "lol/provider/message.hpp"
#include "lol/provider/messages.hpp"
#include "lol/provider/request.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {
class Reminders;
struct HeavyWait;
} // namespace lol::tools

// The seams the agent layer talks through. Production adapts slice 06's tool registry and
// executor to them; tests pass in-process fakes (tests/support/agent_fakes.hpp).
namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::agent {

class Mailbox;

// What a model takes, as far as anyone knows: 0 or nullopt = unknown.
struct ModelLimits {
    std::int64_t window = 0;       // tokens, input and output together
    std::int64_t max_output = 0;   // tokens of one reply
    std::optional<bool> images;    // accepts image input
    std::optional<bool> reasons{}; // takes a reasoning request (the catalog's `reasoning`)
    // From this prompt size on the whole request costs more (ModelHub: dear_from()); 0 = one price.
    std::int64_t dear_from = 0;
};

// Why a run could not go on.
struct Failure {
    enum class Cause : std::uint8_t {
        other,
        provider, // the provider refused or never answered
        content,  // what was sent: its filter refused it, or it breaks on it, the same each time
        human,    // and only a person can change that: payment, a refused key, a key's command
        machine // the same, on this machine, and lol has to start again for it: a certificate that
                // is ruled out here, a key's variable that is not set
    };

    std::string message;
    Cause cause = Cause::other;
};

// `what` in front of the provider's own words.
[[nodiscard]] Failure failure_of(const provider::Error& error, std::string_view what);

// Why a reply that stopped like this is no use: the provider broke it off, or it was cut.
[[nodiscard]] constexpr Failure::Cause cause_of(provider::StopReason stop) {
    return stop == provider::StopReason::error ? Failure::Cause::provider : Failure::Cause::other;
}

// One role's model (main, judge, compact, subagent). The app adapts slice 05's provider::Router
// (retry and failover inside) to it; tests script it. An error here is final for that model: an
// agent's list may stand in (failover.hpp).
class Model {
public:
    virtual ~Model() = default;
    virtual boost::asio::awaitable<std::expected<provider::Message, provider::Error>>
    stream(const provider::Request& request, provider::EventSink& sink) = 0;

    // May ask the provider once; an answer it does not give is an unknown limit, not an error.
    virtual boost::asio::awaitable<ModelLimits> limits(std::string /*model*/) {
        co_return ModelLimits{};
    }

    // The model that does `ref`'s work for `agent` now: another one once lol's own pick did not
    // work, or has spent what it may (docs/idea/04 § Auto staff).
    [[nodiscard]] virtual std::string acting(std::string_view ref, std::string_view /*agent*/) {
        return std::string{ref};
    }

    // `ref` answers, but not usefully: an agent leaves it for its next model.
    virtual void give_up(std::string_view /*ref*/, std::string_view /*why*/) {}
};

// Who stood in when a role's list went on (failover.hpp): the model that failed, the one asked
// next, and why. Here, as the judge and the compactor pass one on and need nothing else of that
// header.
using OnSwitch =
    std::function<void(std::string_view from, std::string_view to, const provider::Error& why)>;

// An already-computed value as an awaitable: a synchronous body behind a coroutine interface,
// without a capturing coroutine lambda (whose state would live in a closure the frame does not
// own).
template <typename T>
boost::asio::awaitable<T> ready(T value) {
    co_return value;
}

struct CallContext {
    std::string_view agent; // the calling agent's name: "main", "worker:src/net"
    std::filesystem::path cwd;
    std::int64_t window =
        0; // the calling model's window in tokens, 0 = unknown: caps scale with it
    // Calls of this same tool in the reply this call came in (1 = alone): `task` sends two or
    // more to the background, so main stays reachable and each report wakes it as it lands.
    std::size_t same_tool = 1;
    // The calling agent's: a call that waits long lets go for a line of the user's. Null: no mail.
    std::shared_ptr<Mailbox> inbox{};
};

struct CallOutcome {
    provider::ToolResult result;
    // The call could not be parsed or repaired (unknown tool, schema mismatch). Three in a row
    // move the agent to its role's next model (docs/idea/03 § Errors).
    bool malformed = false;
    std::optional<provider::Image> image{}; // `read` of a picture, for a model that can see it
    // The tool that ran it, its name repaired (`Edit`, `str_replace` → `edit`); empty = as called.
    std::string tool{};
    // What the call recorded as read: shown to the model only when its output is. A result the
    // loop then spills un-reads them (Toolbox::forget_reads), so an edit asks for a read first.
    std::vector<std::filesystem::path> forget_paths{};
    // Of the call's time, what it waited for its turn (a heavy slot): no work, so the watchdog of
    // done-when items leaves it out.
    std::chrono::steady_clock::duration waited{};
    // The run stops after this step (`ask` with nobody at the keyboard): TurnEnd::Status::asked.
    bool ends_run = false;
    // It let go for a line of the user's before its command ended, which still runs or (is_error)
    // never started: what stands behind it in the reply was written for after that command.
    bool let_go = false;
    // Behind `image`, of a call that shows several (`web {look}` of two pages).
    std::vector<provider::Image> more_images{};
};

class Toolbox {
public:
    virtual ~Toolbox() = default;
    [[nodiscard]] virtual std::vector<provider::ToolDef> defs() const = 0;
    // Calls that only read may run beside each other inside one model step.
    [[nodiscard]] virtual bool parallel_safe(const provider::ToolCall& call) const = 0;

    // Of those, calls bounded by a gate of their own (`task`: the hive's width): they wait on a
    // model, not on the blocking pool, so the per-core cap on a step's parallel calls skips them.
    [[nodiscard]] virtual bool own_bound(const provider::ToolCall& /*call*/) const { return false; }

    virtual boost::asio::awaitable<CallOutcome> call(const provider::ToolCall& call,
                                                     const CallContext& ctx) = 0;

    // A new incoming user or judge message for `agent`: that agent's per-turn tool state (the MCP
    // gateway's repeat and pagination guards, tools::AgentState::turn) starts over. The toolbox
    // is shared across a hive, so only the named agent's state moves.
    virtual void begin_turn(std::string_view /*agent*/) {}

    // Before each model step of `agent`: what changed on disk under it since (a file it read,
    // edited by someone else) goes to its reminders. Disk work off the agent's strand.
    virtual boost::asio::awaitable<void> begin_step(std::string_view /*agent*/) { co_return; }

    // `agent` did not see these after all (its result was spilled): they count as unread again.
    virtual void forget_reads(std::string_view /*agent*/,
                              std::span<const std::filesystem::path> /*paths*/) {}

    // The words of these calls, by their ids, are gone from `agent`'s history: what they showed or
    // wrote of a file is no longer seen (contracts § 3, File-state).
    virtual void forget_shown(std::string_view /*agent*/, std::span<const std::string> /*calls*/) {}

    // What the files of the checkout that `agent` works in hold now, whoever changed them and
    // however, as a text to hand back later: `since` again when none changed from then on but lol's
    // own output and notes in tmp/. Empty: nobody can tell. Disk work off the agent's strand; it
    // throws only when it is cancelled.
    virtual boost::asio::awaitable<std::string>
    files_now(std::string_view /*agent*/, std::filesystem::path /*start*/, std::string /*since*/) {
        co_return std::string{};
    }

    // Where `agent`'s shell is now (`cd` persists between calls); `start` until it has moved.
    [[nodiscard]] virtual std::filesystem::path cwd(std::string_view /*agent*/,
                                                    const std::filesystem::path& start) {
        return start;
    }

    // Where `agent`'s background commands and `pr` waits report; null = this toolbox has none.
    [[nodiscard]] virtual std::shared_ptr<tools::Reminders> reminders(std::string_view /*agent*/) {
        return nullptr;
    }

    // Why a tool this toolbox has is not in defs() now, and what to do instead; empty: it has no
    // such tool, or nothing to say about it.
    [[nodiscard]] virtual std::string why_not(std::string_view /*name*/) const { return {}; }
};

struct ShellResult {
    int exit_code = 0;
    std::string output;     // stdout + stderr, as the tool shows it
    bool truncated = false; // a stream went past its cap: what was hashed or scanned is not all
};

// How a `git diff` of the work tree begins: it would lock the user's index to note which files were
// only touched, whatever GIT_OPTIONAL_LOCKS says, and a commit of theirs at that moment would fail.
inline constexpr std::string_view kLocklessGit = "git -c diff.autoRefreshIndex=false";

// Short, non-interactive commands the harness runs itself (git status, diff stat, gh pr list,
// a command file's `!cmd`). An error is "could not run", a non-zero exit is still a result.
class Shell {
public:
    virtual ~Shell() = default;
    virtual boost::asio::awaitable<std::expected<ShellResult, std::string>>
    run(std::string command, std::filesystem::path cwd) = 0;
};

// failed: it was cancelled or could not finish its turn.
enum class AgentPhase { start, done, failed };

struct Verdict;

// Where one phase of a run ends and the next begins with a smaller context (docs/idea/03
// § Compaction: a plan that landed, before its build). Who runs the agent decides when.
class HandOver {
public:
    virtual ~HandOver() = default;

    // Asked before every request: what the next phase has to know, when it begins now. Once.
    virtual boost::asio::awaitable<std::optional<std::string>> due() = 0;
    // The compaction that followed, in tokens. Not called when the context was too small for one,
    // or an Esc ended it.
    virtual void done(std::int64_t before, std::expected<std::int64_t, Failure> after) = 0;
};

// What the UI and the session log see. Called from any agent's strand: implementations are
// thread-safe. Every method has a no-op default so a sink overrides only what it shows.
class Observer {
public:
    virtual ~Observer() = default;

    virtual void on_text(std::string_view /*agent*/, std::string_view /*delta*/) {}

    // lol's own lines under main's text, each name in them as it is: who renders text as markdown
    // marks those up first (ui::literal).
    virtual void on_lines_below(std::string_view text) { on_text("main", text); }

    virtual void on_tool(std::string_view /*agent*/, const provider::ToolCall& /*call*/) {}

    virtual void on_tool_result(std::string_view /*agent*/,
                                const provider::ToolResult& /*result*/) {}

    virtual void on_agent(std::string_view /*name*/,
                          std::string_view /*role*/,
                          AgentPhase /*state*/,
                          std::string_view /*model*/,
                          const std::vector<std::string>& /*files*/) {}

    virtual void on_usage(std::string_view /*agent*/,
                          std::string_view /*model*/,
                          const provider::Usage& /*usage*/) {}

    // Main's work goes to the judge, who is that model: the evidence is collected, then on_judge().
    virtual void on_judging(std::string_view /*model*/) {}

    virtual void on_judge(const Verdict& /*verdict*/) {}

    // `✉ from → to: text`
    virtual void
    on_mail(std::string_view /*from*/, std::string_view /*to*/, std::string_view /*text*/) {}

    virtual void
    on_compact(std::string_view /*agent*/, std::int64_t /*before*/, std::int64_t /*after*/) {}

    // Out of fuel: whoever asks this model waits. It is over once that time has passed, the run
    // ended, or with on_unpark().
    virtual void on_park(const provider::Park& /*park*/) {}

    // The user wrote, or picked a model: whoever waits for fuel asks again now, and who is refused
    // once more says it in an on_park() of its own.
    virtual void on_unpark() {}

    // The provider is down and the run waits for it, without an end: once per outage, however many
    // agents wait. `why`: "503", or what the connection said.
    virtual void on_wait(std::string_view /*provider*/,
                         std::chrono::system_clock::time_point /*since*/,
                         std::string_view /*why*/) {}

    // It answered again, or (not `answered`) nobody waits for it any more.
    virtual void on_wait_over(std::string_view /*provider*/, bool /*answered*/) {}

    // A command of `agent` waits for a slot of the heavy queue; not `waits`: that is over, as it
    // runs, or gave up its place.
    virtual void on_queue(std::string_view /*agent*/,
                          std::string_view /*command*/,
                          const tools::HeavyWait& /*wait*/,
                          bool /*waits*/) {}

    // The agent asks for a reply: `model` first, then what stands in for it.
    virtual void on_ask(std::string_view /*agent*/, std::string_view /*model*/) {}

    // The agent's reply was cut off and is asked again: its text since its last other event is
    // void.
    virtual void on_restart(std::string_view /*agent*/) {}

    // One line the user should see that belongs to no agent's reply.
    virtual void on_notice(std::string_view /*text*/) {}

    // A tool exchange completed (every call has its result), so `history` is a point a resume
    // can continue from. The session checkpoints it: a kill mid-run loses only the step in flight.
    virtual void on_exchange(std::string_view /*agent*/, const provider::Messages& /*history*/) {}
};

} // namespace lol::agent
