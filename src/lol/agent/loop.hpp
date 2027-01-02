#pragma once

#include "lol/agent/batch.hpp"
#include "lol/agent/compact.hpp"
#include "lol/agent/imports.hpp"
#include "lol/agent/mailbox.hpp"
#include "lol/agent/ports.hpp"
#include "lol/agent/repeat.hpp"
#include "lol/agent/report.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/strand.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace lol::agent {

class CommandLog;

// What one reply may take: `wanted`, the model's own limit, and never more than a quarter of a
// known window, so that a small one keeps room for the history.
[[nodiscard]] std::int64_t reply_room(const ModelLimits& limits, std::int64_t wanted);

struct AgentSpec {
    std::string name = "main";
    std::string role = "main";
    std::vector<std::string> models; // the role's list; three malformed calls in a row → next
    // How many leading models of `models` are a chain the user named: only they may go on to their
    // next model after a content refusal.
    std::size_t content_failover = 0;
    std::string system;
    // The volatile end of the system prompt (split_volatile: date, staff, git, tree): sent after
    // the cached block, so a resume or a staff change keeps the long stable part warm.
    std::string system_tail{};
    // Takes system_tail's place once a compaction rewrites the history: until then the vendor has
    // it cached behind the old one, and the session told the agent what changed. Empty: nothing.
    std::string next_tail{};
    int max_tokens = 32000;
    std::int64_t window = 128'000; // for a model whose real one nobody knows
    CompactPolicy compact;
    // Does this final text report, or does the agent wait for something it started? A turn that
    // ends without the report while a command of this run works in the background is a wait.
    bool (*reported)(std::string_view) = &is_final_report;
    // False in a judged run: there the judge says whether the goal needs what still runs (drive()).
    bool waits_for_commands = true;
    // Instruction files not yet shown to this agent; each agent has its own context window.
    std::optional<imports::InstructionSet> instructions;
    // Off unless passed (`--max-turns`): docs/idea/03 § No default caps.
    int max_turns = 0;
    // The session's id: with the name, the prompt-cache key (`<session>:<name>`), so two sessions,
    // or two agents of one, never share a cache entry.
    std::string session{};
    // What the user can do when a failed main has to end its turn: nothing goes on with a message.
    std::string_view go_on = "`lol -c` goes on from here";
    // What its spawner chose (`task {thinking}`); unset = the default by tier and role (02).
    std::optional<provider::Reasoning> thinking{};
    // With its background agents at work, a step that only asks git how the tree stands, the third
    // since their last mail, waits for the next one first, this long at most: such steps otherwise
    // go on for as long as the agents work, and each one sends the whole context.
    std::chrono::milliseconds look_hold{std::chrono::seconds{60}};
    // The end of a run waits this long for what its merge started before the user hears of it: most
    // merges start nothing, and the next look says so.
    std::chrono::milliseconds quiet_wait{std::chrono::seconds{5}};
    // While its own work is waited for, what its last request cached is read again this often
    // (keep_warm()): Anthropic keeps it for five minutes from the start of a request.
    std::chrono::milliseconds warm_every{std::chrono::minutes{4}};
    // Every reply is cut off, however short and whichever model: asked again after each of these,
    // then the run ends. Each round costs a few cut replies, so there are few, far apart.
    std::array<std::chrono::milliseconds, 3> cut_waits{
        std::chrono::minutes{10}, std::chrono::minutes{30}, std::chrono::minutes{90}};
};

// What the agent borrows; the app (or a test) owns all of it and outlives the agent.
struct Services {
    Model& model;
    Toolbox& tools;
    Observer& observer;
    std::filesystem::path cwd;
    std::filesystem::path scratch_dir; // tmp/lol under the repo: spilled tool output
    std::shared_ptr<Mailbox> inbox;    // null = no mail
    CommandLog* commands = nullptr;    // every tool call, for the judge
    Compactor* compactor = nullptr;    // null = elision only
    std::function<Pins()> pins{};      // goal + gaps, re-injected after a compaction
    HandOver* hand_over = nullptr;     // null = this agent's work has one phase
    Progress* progress = nullptr; // plan, work done and PRs pinned at a compaction; null = none
    std::function<std::chrono::steady_clock::time_point()> now{}; // unset = steady_clock (tests)
    std::function<std::chrono::system_clock::time_point()>
        wall_now{}; // unset = system_clock (tests)

    // --max-cost, in USD, and what is left of it now.
    struct Cap {
        double of = 0;
        double left = 0;
    };

    std::function<std::optional<Cap>()> cap{}; // unset or nullopt: there is none
    // Do the run's checks pass on the files as they are now, some of which it changed and no commit
    // holds? Asked after kQuietSteps without an edit. Unset: nobody knows, and nothing is said.
    std::function<boost::asio::awaitable<bool>()> proven{};
    // The cached part of its system prompt from a summary on, asked at each one: the history that
    // told the agent what changed in it since is gone then. Unset or empty: it stays as it is. No
    // Esc reaches it, and it does not throw: what it answers is what the agent goes on behind.
    std::function<boost::asio::awaitable<std::string>()> system{};
    // The keys lol knows, as they are now, for what the agent cuts and what the judge reads. Unset:
    // the key shapes alone.
    std::function<const config::Scrubber*()> scrubber{};

    [[nodiscard]] const config::Scrubber* known() const { return scrubber ? scrubber() : nullptr; }
};

// From here (in % of the compaction threshold; of the window when off) the agent is told, once
// per crossing, that its context fills.
inline constexpr std::int64_t kContextNotePercent = 75;
// With this share of --max-cost or --max-turns left main is told, once, to land what it has; and
// earlier, when so many steps as dear as its last ones would not fit any more: the commit, what
// it takes to ship it, the report.
inline constexpr double kCapReserve = 0.2;
inline constexpr int kClosingSteps = 3;
// So many steps in a row without an edit are looks and trials: when the checks pass by then and no
// commit holds the work, main is told to commit. Seen: a third of what 32 runs cost was spent
// between the last proof and the commit.
inline constexpr int kQuietSteps = 4;
// What a request that overflowed says when /autocompact is off: the user's two ways on.
inline constexpr std::string_view kContextFull = "context full; /compact or /autocompact on";
inline constexpr std::size_t kSpillPreview = 2048;    // inline head of a spilled result
inline constexpr std::size_t kSpillNoticeMax = 512;   // room kept for one spill notice
inline constexpr std::size_t kReminderReserve = 8192; // reminders and mail shown with a step
inline constexpr int kLoopNote = 3;                   // the 3rd identical call gets a reminder
inline constexpr int kLoopRefuse = 8;                 // the 8th is refused
// The same of a call that says something new each time, and no file changed. Two cases look alike:
// a poll of something outside (a deploy, a queue), which is right to go on, and a test whose output
// has a number of its own in each run (a seed, an uptime), which goes round. So it is told how to
// wait at the 12th, the 24th and the 36th: well past what a person would look by hand. The 40th is
// refused: a poll a minute has had more than half an hour by then, one command can wait for the
// rest, and what goes round is paid for 40 times, not without end.
inline constexpr int kRunsNote = 12;
inline constexpr int kRunsRefuse = 40;
inline constexpr int kMalformedSwitch = 3;
// Calls in a row whose results were all seen before since the last change: one reminder.
inline constexpr int kSameResultsNote = 6;
inline constexpr std::size_t kSeenResultsKept = 4096; // past it, nothing more is remembered
// Where the prompt and tools alone come close to the threshold, every step would pay for a summary.
// So a due compaction waits until the context grew by half of what the last one left, as long as
// the next request fits; where it is tight, by this share of the threshold (in %).
inline constexpr std::int64_t kCompactGrowthPercent = 10;
// A request the window refused is compacted and sent again this often, tighter each time.
inline constexpr int kOverflowTries = 2;
// Steps in a row in which no call ran (refused, malformed, cut) end the turn; one whose calls were
// cut at the output limit counts double: it paid for a whole reply.
inline constexpr int kDeadSteps = 8;
inline constexpr std::size_t kUserLinesKept = 32;
inline constexpr int kTruncatedRetries = 2; // "continue" asks after a reply cut at max_tokens
// A reply that was cut off after this many tokens may have been too long for the connection, and
// half of that is asked for. One cut earlier is no matter of its length.
inline constexpr std::int64_t kLongReply = 4096;

// A wait keeps the cache warm for an hour at most, and an agent does it so often in all: by then it
// has cost about what marks that last an hour do (writing it all once at twice the input price,
// against a twentieth or a tenth for each reading), and the router goes over to those.
inline constexpr int kWarmPerWait = 14;
inline constexpr int kWarmInAll = 30;
// Writing a smaller context anew costs a few cents at most.
inline constexpr std::int64_t kWarmFrom = 20'000;

struct TurnEnd {
    // asked: a tool asked the user with nobody at the keyboard (CallOutcome::ends_run).
    enum class Status { end_turn, cancelled, failed, asked };

    Status status = Status::end_turn;
    // The final assistant text (end_turn; also when an Esc came while it waited after it), or the
    // reason (failed).
    std::string text;
    Failure::Cause cause = Failure::Cause::other; // of a failed turn
    // Not the model's word: lol ended the turn, and `text` says why. Another try may get further,
    // so a judged run goes on with it (the ladder); in any other it is a failure.
    bool stopped = false;
    // A failed turn: what it had reported by then, with more to do after it. Empty: nothing.
    std::string reported{};
};

// One agent: a model and its tools, looping until the model ends its turn. Runs on its own
// strand; `cancel` and `inbox` are the only ways in from other threads.
class Agent {
public:
    Agent(boost::asio::any_io_executor executor, AgentSpec spec, Services services);

    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;
    Agent(Agent&&) = delete;
    Agent& operator=(Agent&&) = delete;
    ~Agent() = default;

    // Resume (-c/-r): seeds the history from the store. Only before the first run: a live
    // history is never swapped underneath the loop. `prefix`: prefix() of the agent that sent it
    // last; behind the same prompt and tools its signed thinking still holds. 0: nobody knows, and
    // it goes. `sent_at`: when that agent last sent it, to the model this one starts with; behind
    // the same prefix the vendor may still have it cached. Unset: nobody knows, so it has not.
    [[nodiscard]] std::expected<void, std::string>
    restore(provider::Messages history,
            std::uint64_t prefix = 0,
            std::optional<std::chrono::system_clock::time_point> sent_at = std::nullopt);

    [[nodiscard]] std::uint64_t prefix() const { return prefix_; }

    // When the last reply behind that prefix began; unset: none did.
    [[nodiscard]] std::optional<std::chrono::system_clock::time_point> sent_at() const {
        return sent_at_;
    }

    // What its next request carries besides the messages: model, system, tools, thinking, session.
    // A summary on the same model, and a /compact between two runs, ask with the same, so the
    // vendor reads the conversation from its cache.
    [[nodiscard]] provider::Request request_shape() const;

    // What of the system prompt is behind the cached part now (AgentSpec::next_tail).
    [[nodiscard]] const std::string& system_tail() const { return spec_.system_tail; }

    // Appends `user_text` (empty: what news() brought is there) and loops model ↔ tools until
    // end_turn, Esc, or a hard error.
    // Mail that arrives while the model is ending its turn keeps the loop going. A cancelled
    // agent stays cancelled (run returns at once) until clear_cancel: Esc stops a whole drive,
    // and an agent cancelled while it waited for a slot never starts.
    [[nodiscard]] boost::asio::awaitable<TurnEnd> run(std::string user_text);
    // Waits until a background agent, a `pr` wait or a command started in this run, or since the
    // session began, reports. True: it is in the conversation as the next turn, and run({}) goes on
    // with it, whatever comes between the two. False: nothing is left to wait for, or an Esc came
    // first, or `at_most` passed.
    enum class Since : std::uint8_t { run, session };
    [[nodiscard]] boost::asio::awaitable<bool>
    news(Since since, std::optional<std::chrono::milliseconds> at_most = std::nullopt);
    // Is any of that still at work? After a news() that came back empty: it did not end in time.
    [[nodiscard]] bool awaits(Since since) const;
    // The same for the end of a run, whatever its last words were: waits for what its merges
    // started on their base branches, a deploy, as long as each may take. True: one turned red, or
    // somebody wrote meanwhile. `waits` is called when the user is told of the wait.
    [[nodiscard]] boost::asio::awaitable<bool> landed(std::function<void()> waits);

    // Esc: aborts the in-flight model stream and tool calls; safe from any thread.
    void cancel();

    // A new user turn after Esc (the REPL's next line, a follow-up task): runs may start again.
    // Call between runs, never during one.
    void clear_cancel();

    [[nodiscard]] bool cancelled() const { return cancelled_; }

    // Lines the user typed while this agent ran (at most kUserLinesKept, newest last): part of
    // the goal, pinned and shown to the judge.
    [[nodiscard]] const std::vector<std::string>& user_lines() const { return user_lines_; }

    // The signal Esc fires for the current turn: bind work done on this agent's behalf outside
    // run() (evidence, the judge) to it. Shared with the handler cancel() posts, which may run
    // after this agent is gone; clear_cancel swaps in a fresh one so a late emit hits nothing.
    [[nodiscard]] std::shared_ptr<boost::asio::cancellation_signal> signal() const;

    // Also called on `cancel` (the hive stops the agents this one is waiting on). Register
    // before the agent runs.
    void on_cancel(std::function<void()> listener) {
        cancel_listeners_.push_back(std::move(listener));
    }

    // `/compact`: summarise now, whatever the threshold.
    [[nodiscard]] boost::asio::awaitable<std::expected<void, Failure>> compact_now();

    [[nodiscard]] const provider::Messages& history() const { return history_; }

    // `text` without the keys lol knows: what is cut goes through this first.
    [[nodiscard]] std::string scrubbed(std::string_view text) const;

    [[nodiscard]] const config::Scrubber* known() const { return services_.known(); }

    // How long it only waited so far (CI, a review, a command, a heavy slot), with no agent of its
    // own at work meanwhile.
    [[nodiscard]] std::chrono::steady_clock::duration held() const { return held_; }

    // Did run() take its text into the history? Not when an Esc came first.
    [[nodiscard]] bool heard() const { return heard_; }

    [[nodiscard]] const provider::Usage& usage() const { return usage_; }

    [[nodiscard]] const AgentSpec& spec() const { return spec_; }

    [[nodiscard]] std::string_view model() const;

    [[nodiscard]] const boost::asio::strand<boost::asio::any_io_executor>& strand() const {
        return strand_;
    }

    // Goes on with other models, its context kept. Between runs only.
    void use_models(std::vector<std::string> models);

    // Its reasoning from the next request on (a follow-up's `thinking`). Between runs only.
    void use_thinking(std::optional<provider::Reasoning> thinking) { spec_.thinking = thinking; }

private:
    // Wakes wait_for_news(): something was posted, or Esc.
    struct Alarm;

    // Why a compaction runs: the threshold, a request the window refused, or `/compact`. Only the
    // last may fail: the others fall back to the pins and the newest messages, never end the run.
    enum class Why : std::uint8_t { due, overflow, user };
    boost::asio::awaitable<std::expected<void, Failure>> maybe_compact(Why why);
    boost::asio::awaitable<std::optional<TurnEnd>> compact_for_request(Why why);
    // What the history had in `was` and has no longer was not seen, as far as the files go.
    void forget_gone(const provider::Messages& was);
    // The history was rewritten from `was`, of `before` tokens, to what it has now: what was
    // remembered of where its results stand, and of which calls said nothing new, no longer holds.
    // `summarised`: a summary stands for its older messages. Called with cancellation disabled:
    // half of it is a history that nobody knows was changed.
    boost::asio::awaitable<void>
    rewritten(const provider::Messages& was, std::int64_t before, bool summarised);
    boost::asio::awaitable<Pins> gather_pins();
    // Before each request: what changed on disk, what background work said, and the context note,
    // on the message the request ends with.
    boost::asio::awaitable<void> begin_step();
    boost::asio::awaitable<void> hold_looks(std::span<const provider::ToolCall> calls);
    [[nodiscard]] std::optional<std::string> context_note();
    [[nodiscard]] std::optional<std::string> cap_note();
    [[nodiscard]] boost::asio::awaitable<std::optional<std::string>> proven_note();
    // What a call that ran says of the work: a file changed, how many items its list has open.
    void note_work(std::string_view tool, const provider::ToolCall& call);
    // What the next request takes, prompt and tools included: the provider's count, or before it
    // has counted this history, an estimate at the density it counted the last one with.
    [[nodiscard]] std::int64_t context_tokens() const;
    [[nodiscard]] std::int64_t window() const;
    // Of a reply, before what the model that is asked can give (reply_room).
    [[nodiscard]] std::int64_t wanted_reply() const;
    // What a step's output is a share of: the window, or less where a longer prompt costs more.
    [[nodiscard]] std::int64_t room() const;
    // Where it compacts, for the model the next request goes to; nullopt = /autocompact off.
    [[nodiscard]] std::optional<std::int64_t> threshold() const;
    // The tools as every request of this run offers them (a run changes nothing of them, nor of the
    // system prompt). When they differ from the last run's, no thinking made behind those is
    // replayed.
    void take_tools();
    // Nothing cached would survive anyway: no request yet, a gap past cache_life(), another model
    // or another prefix.
    [[nodiscard]] bool cache_cold() const;
    // Runs beside a wait for the run's own work, never for the user, and is never done by itself:
    // the wait's end, by an Esc too, ends it at once.
    boost::asio::awaitable<void> keep_warm();
    // False: nothing was read, so nothing will be.
    [[nodiscard]] boost::asio::awaitable<bool> warm_once();
    [[nodiscard]] std::chrono::steady_clock::time_point now() const;
    // Compacts where Services::hand_over says the next phase begins. Never ends the turn.
    boost::asio::awaitable<void> hand_over();
    boost::asio::awaitable<void> hand_over_bound();
    // After end_turn: the mail and reminders to go on with. Waits for them while something that
    // will report still runs (docs/idea/03 § Waiting); empty = the turn is over. A background agent
    // always holds it; a `pr` wait, which ends by itself, and a command only if asked.
    enum class Hold : std::uint8_t { agents, merged, what_ends, all };
    boost::asio::awaitable<std::vector<std::string>> wait_for_news(
        Hold hold,
        Since since,
        std::chrono::steady_clock::time_point until = std::chrono::steady_clock::time_point::max(),
        std::function<void()> waits = {});
    [[nodiscard]] std::vector<std::string> collect_news();
    boost::asio::awaitable<bool> take_news(Since since,
                                           std::chrono::steady_clock::time_point until);
    boost::asio::awaitable<bool> take_landed(std::function<void()> waits);
    // wait_for_news() behind a whole report. What has nothing to add to that is told with the next
    // request, whichever agent makes it: it goes to `later`.
    boost::asio::awaitable<std::vector<std::string>> news_behind_report(
        Hold hold, std::vector<std::string>& later, std::function<void()> waits = {});
    boost::asio::awaitable<TurnEnd> run_on_strand(std::string user_text);
    // Model and tools in turn until the turn ends; what it reports on the way goes into `report`.
    boost::asio::awaitable<TurnEnd> take_turns(Report& report);
    // One request, to the agent's model, else to the next of its list.
    struct Asked;
    boost::asio::awaitable<Asked> ask_model(provider::Request& req);
    // Every reply was cut off, as often as the provider layer asks again (15 § 2). What a person
    // would do, one step a call: ask for shorter replies, take the next model, come back later.
    // False: all of it was tried.
    boost::asio::awaitable<bool> go_on_after_cut(const provider::Error& error);
    // The provider answered with `error`. Unset: what it did not take was mended (each way once),
    // or the next model or another try may do, so the request is made again. Else how the turn
    // ends.
    boost::asio::awaitable<std::optional<TurnEnd>> after_error(const provider::Error& error);
    // What the user read of a reply that an Esc or a signal stopped, for the line that goes on from
    // it: its text alone, marked as cut.
    void keep_stopped_reply(Asked& asked);
    // Counts what a reply took. `answered`: the ref that was asked for, not the id the provider
    // answers with (a bare or dated one): the ref is what has a price.
    void count_usage(const provider::Message& reply, std::string_view answered);
    // The model said its last word, `said`. Unset: something came in, and it goes on with that.
    boost::asio::awaitable<std::optional<TurnEnd>> end_turn(std::string said, Report& report);
    boost::asio::awaitable<std::vector<CallOutcome>>
    run_calls(const std::vector<const provider::ToolCall*>& calls,
              std::span<const std::size_t> batch_of,
              std::vector<Ran>& ran);
    // For the judge: every call that ran is a fact, whatever the tool.
    void
    record_call(const provider::ToolCall& call, const CallOutcome& outcome, std::uint64_t started);
    // `same_tool`: calls of this tool in the reply (CallContext::same_tool).
    boost::asio::awaitable<CallOutcome> run_one(const provider::ToolCall& call,
                                                std::size_t same_tool);
    // The call counted. Once it has run too often with nothing changed: why it does not run.
    boost::asio::awaitable<std::optional<provider::ToolResult>>
    guard(const provider::ToolCall& call);
    // The call ran: its count starts over when it says something new. An Esc leaves its result.
    boost::asio::awaitable<void> note_answer(const provider::ToolCall& call,
                                             const CallOutcome& outcome);
    // Forgets the counts of repeated calls once someone edited a file or HEAD moved.
    void notice_changes();
    void after_call(const provider::ToolCall& call,
                    const CallOutcome& outcome,
                    std::vector<std::string>& reminders);
    // Remembers what the call brought. True: the kSameResultsNote-th call in a row that brought
    // nothing new, and it gets a reminder (never a refusal: it may be waiting on purpose).
    // `fingerprint`: the call's.
    [[nodiscard]] bool note_seen(const provider::ToolCall& call,
                                 const CallOutcome& outcome,
                                 std::uint64_t fingerprint);
    // The call brought what it brought before and the history still holds: one line that points
    // there (repeat.hpp). `asked_again`: its last answer was such a line, so the model did not
    // find it and gets the whole result.
    [[nodiscard]] Body point_back(const provider::ToolCall& call,
                                  CallOutcome& outcome,
                                  std::uint64_t fingerprint,
                                  bool asked_again);
    // The same call twice in one reply, once it is known which results are shown `whole`: the first
    // answers for both. Remembers where the others will stand.
    void point_within_step(std::span<Body> bodies,
                           std::span<CallOutcome> outcomes,
                           const std::vector<bool>& whole);
    // Per call: is its result shown whole? `outcomes` in the order of `calls`, the step's.
    std::vector<bool> apply_output_budget(std::span<const provider::ToolCall> calls,
                                          std::vector<CallOutcome>& outcomes,
                                          std::size_t reserved);
    // Does this edit or write go to a scratch file (the repo's tmp/, the session's scratchpad)?
    // What was checked before it still holds for the tree.
    [[nodiscard]] bool into_scratch(const provider::ToolCall& call);
    // This call did not run; `told` says why.
    void dead_call(std::string_view told);
    // What one step shows of tool output: tools::step_cap_bytes of the window.
    [[nodiscard]] std::size_t step_budget() const;
    std::expected<std::filesystem::path, std::string> spill(std::string_view stem,
                                                            std::string_view text);
    // An Esc came before a request carried the user's last lines: unread again, and out of the
    // history and the goal, where the next run would have them twice.
    void put_back_unsent();
    // Both take nothing once cancelled: what is unread is for the line that goes on.
    // `from_user`: the user's lines go there instead of into the result, kept apart from the rest.
    std::vector<std::string> collect_mail(std::vector<std::string>* from_user = nullptr);

    boost::asio::strand<boost::asio::any_io_executor> strand_;
    std::shared_ptr<Alarm> alarm_;
    ModelLimits limits_{};           // of the model the next request goes to
    std::uint64_t started_from_ = 0; // background commands of an earlier run are not waited for
    AgentSpec spec_;
    std::optional<imports::InstructionSet> rules_; // spec_.instructions, none shown yet
    Services services_;
    std::vector<provider::ToolDef> tools_; // take_tools()
    provider::Messages history_; // shared with each request made from it, and the session's copy
    provider::Usage usage_;
    std::size_t model_index_ = 0;

    // The same call again and again, since anything changed.
    struct Repeat {
        int count = 0;                          // since it last said something new
        int runs = 0;                           // whatever it said
        std::unordered_set<std::uint64_t> said; // gist() of each answer
        // Toolbox::files_now() once it had run, from the second time on: a shell line changes files
        // too (`sed -i`), which no edit tells of, and what the call itself writes is no change.
        // Empty: nobody can tell, and nobody is asked again.
        std::optional<std::string> files;
    };

    std::map<std::uint64_t, Repeat> repeats_;        // by the call's fingerprint
    std::unordered_set<std::uint64_t> seen_results_; // tool + result since the last change
    std::unordered_set<std::uint64_t> pointed_;      // calls whose last answer was a line
    Brought brought_;                                // where history_ holds what each call brought
    std::uint64_t counted_at_epoch_ = 0;             // the edits and the HEAD repeats_ counts from
    std::string counted_at_head_;
    mutable std::mutex cancel_mu_;
    std::shared_ptr<boost::asio::cancellation_signal> cancel_signal_ =
        std::make_shared<boost::asio::cancellation_signal>();
    std::uint64_t prefix_ = 0; // fnv1a of the system prompt and tools last sent
    // When the last reply behind this prefix began, for whether its cache is still warm; unset =
    // none did. Not when the call was made: an outage is waited out inside it. Wall time: a lol
    // that was stopped, and a laptop that was asleep, count.
    std::optional<std::chrono::system_clock::time_point> sent_at_{};
    std::string sent_model_{};
    std::string cut_text_;         // their text, for the reply that continues them
    std::int64_t reply_limit_ = 0; // what a reply may take after longer ones were cut off; 0 = all
    std::size_t cut_waits_ = 0;    // of AgentSpec::cut_waits, since the last complete reply
    std::size_t dead_in_step_ = 0; // calls of this step that did not run: refused, malformed, cut
    std::string dead_why_;         // what the last of them was told, its first line
    std::int64_t cut_at_ = 0;      // the last reply was cut at this output limit; 0 = it was not
    std::vector<std::string> user_lines_; // what the user typed while it ran, newest last
    std::vector<Mail> unsent_;       // the user's lines taken since the last request, on the strand
    std::int64_t prefix_tokens_ = 0; // the system prompt and tools last sent, at bytes / 4
    std::int64_t settled_ = 0;       // the context right after the last compaction; 0 = none yet
    std::chrono::steady_clock::duration held_{};
    double density_ = 1; // token_density() before the last compaction
    std::vector<std::function<void()>> cancel_listeners_;
    // The provider has broken on the request under way, and on what it was before, since then.
    std::optional<std::chrono::system_clock::time_point> broken_since_;
    // Long-lived per-agent pool; each model turn bump-allocates from a monotonic arena over it.
    std::pmr::unsynchronized_pool_resource pool_;
    // The ints and bools last, together: spread among the members above, they padded the class.
    int malformed_streak_ = 0;
    int same_results_ = 0;     // calls in a row whose result was already seen
    int turns_ = 0;            // model requests over the agent's life: --max-turns spans a drive
    int truncated_streak_ = 0; // text replies cut at max_tokens in a row
    int dead_steps_ = 0;       // steps in a row in which no call ran
    int overflows_ = 0;        // compactions in a row for a request that was refused as it was
    int looks_ = 0;            // steps that only asked git how the tree stands, since any news
    int warmed_ = 0;           // warm_once() since the last request
    int warmed_in_all_ = 0;
    bool started_ = false; // run() was called: restore() is refused from here on
    bool heard_ = false;
    bool switch_model_ = false;     // the streak crossed kMalformedSwitch in this reply
    bool opens_batches_ = false;    // the batch tool is among tools_
    bool settling_ = false;         // the first count after a compaction becomes settled_
    bool thinking_retried_ = false; // sent once more without the thinking a 400 refused
    bool elide_hard_ = false;       // the last compaction left it above kAfterCompactPercent
    bool context_noted_ = false;    // told of kContextNotePercent since the context last fell below
    bool cap_noted_ = false;
    std::optional<double> cap_left_; // of Services::cap, at the last step
    double step_cost_ = 0; // what a step cost lately: the dearest, half of it a step later
    int quiet_ = 0;        // steps since its last edit
    bool edited_ = false;
    bool proven_told_ = false; // since its last edit
    // May Services::proven say yes now? Not after a no, until a command passed or news came: with a
    // red check left standing, git would be asked at every step.
    bool proof_moved_ = true;
    bool pictures_ = false;         // history_ may hold some
    bool content_left_out_ = false; // the last output was to blame, and it was asked without it
    bool asks_on_ = false; // nothing else is left to change about a request its provider breaks on
    std::size_t open_items_ =
        0;                     // of the last todo list it sent after an edit; older ones are plans
    bool asked_empty_ = false; // an empty final reply was asked again once
    bool asked_written_ = false; // told once that a call written as text does not run
    std::atomic<bool> cancelled_{false};
};

// Canonical form of a call for the loop detector: tool name + args with keys sorted, so
// `{"a":1,"b":2}` and `{"b":2,"a":1}` are the same call. Allocates from `arena`.
[[nodiscard]] std::uint64_t call_fingerprint(const provider::ToolCall& call,
                                             std::pmr::memory_resource& arena);

} // namespace lol::agent
