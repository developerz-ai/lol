#pragma once

#include "lol/agent/ports.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/provider/messages.hpp"
#include "lol/provider/request.hpp"
#include "lol/tools/state.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent {

// `/autocompact`: auto (the window rule), a fixed percentage, or off (contracts § 11).
struct CompactPolicy {
    enum class Mode { automatic, percent, off };

    Mode mode = Mode::automatic;
    int percent = 0;

    // "50%", "50", "auto", "off".
    [[nodiscard]] static std::expected<CompactPolicy, std::string> parse(std::string_view arg);
    [[nodiscard]] std::string str() const;
};

// By itself it compacts at so many tokens, or when a smaller window is full: every step reads the
// whole context again, and a summary costs about what 13 steps save. Not lower without an eval:
// what a summary leaves out is read again, or missed.
inline constexpr std::int64_t kAutoCompactTokens = 200'000;
// Where a longer prompt costs more, all of it (ModelLimits::dear_from), it compacts this much (in
// %) before that: room for the summary's own request, and little to lose if the run ends here.
inline constexpr std::int64_t kBeforeDearPercent = 3;
inline constexpr std::int64_t kKeepVerbatimTokens = 20'000;
inline constexpr std::size_t kElideAfterTurns = 10;
// A hand-over compacts from here on; below, the summary costs more than it saves (contracts § 11).
inline constexpr std::int64_t kHandOverTokens = 50'000;
// A summary cut at the output limit is asked again once, each section at most this many lines.
inline constexpr int kConciseSectionLines = 8;
// A summary may take this many tokens in the smallest window: less holds no goal and next step.
inline constexpr std::int64_t kSummaryFloor = 1'000;
// The shares below are of the compaction threshold, not of the window, so on a big window they
// still come before the compaction they lead up to.
// After a summary the history should sit below this share of the threshold (in %): above it, the
// next turns would compact again at once, so tool output is elided harder.
inline constexpr std::int64_t kAfterCompactPercent = 60;
// Elision alone is enough only below this share of the threshold (in %). What it leaves is written
// to the cache anew, at 1.25 of a fresh token. A summary reads the history at a tenth (the newest
// Claude and GPT models: a twentieth), and costs about 15k tokens' worth of output and 1.25 of the
// 30k it leaves: 60k in all at most for a history of 150k. Above 40 % elision costs more than that,
// and the next compaction is due sooner.
inline constexpr std::int64_t kElisionEnoughPercent = 40;
// From this share of the threshold (in %), superseded and stale reads are elided early.
inline constexpr std::int64_t kEarlyElidePercent = 50;

// Tokens at which this window compacts; nullopt = never (`off`). `dear_from`: the prompt size from
// which the model's price is higher for the whole request, 0 = one price. A percentage the user
// set stands as it is, up to where the window is full: past that the next request does not fit.
[[nodiscard]] std::optional<std::int64_t> compact_threshold(const CompactPolicy& policy,
                                                            std::int64_t window,
                                                            std::int64_t max_output,
                                                            std::int64_t dear_from = 0);

// History size in tokens: the last reported usage plus ~4 bytes/token for what came after.
[[nodiscard]] std::int64_t estimate_tokens(const provider::Messages& history);

// Does a reply in it say what the provider counted? Not right after a summary: then
// estimate_tokens() knows nothing of the system prompt and the tools.
[[nodiscard]] bool has_reading(const provider::Messages& history);

// How long the vendor keeps what the last reply says it cached (provider::cache_life); five minutes
// when there is no such reply.
[[nodiscard]] std::chrono::minutes cache_life(const provider::Messages& history);

// What the provider counted for the last request it answered, over what `prefix` tokens of system
// prompt and tools and the bytes of the messages come to: dense text (JSON, code, CJK) is more
// tokens than bytes / 4. Between 1 and 3; 1 without a reading.
[[nodiscard]] double token_density(const provider::Messages& history, std::int64_t prefix);

// Step 1, no model call: tool results older than the last `keep_turns` assistant turns become
// `[elided: <tool> <first line>]`. Returns how many were elided. When any were, the last usage
// reading is kept less the bytes taken out (the provider's count stays the base: call arguments
// and text are in it, not in the bytes), and every older one is dropped. That line is cut, so
// the keys of `known` go out of the result first.
std::size_t elide_old_tool_output(provider::Messages& history,
                                  std::size_t keep_turns = kElideAfterTurns,
                                  const config::Scrubber* known = nullptr);

// The calls whose words `now` no longer has as `was` had them: a result that was elided or left
// out, or a call that a summary stands for. Of a batch, the calls it carried, by the ids they ran
// with.
[[nodiscard]] std::vector<std::string> calls_gone(const provider::Messages& was,
                                                  const provider::Messages& now);

// Early, cache-friendly elision (from kEarlyElidePercent of the threshold): a `read` result that a
// later read of the same path and range supersedes becomes a stub, and one an edit or write of
// its path made stale later is dropped. Applied only when it saves at least `min_tokens`, so the
// cached prefix changes in rare batches, never a little every step. Returns the tokens saved
// (0 = nothing changed); when any were, usage readings change as for elide_old_tool_output.
// Neither elision takes a result that a line of repeat.hpp, in a message it keeps, points at.
// Scratch comes from `arena` (the turn's): it runs before each request past 50 %.
std::int64_t elide_superseded_reads(provider::Messages& history,
                                    std::int64_t min_tokens,
                                    std::pmr::memory_resource& arena);

// The provider refused the content of a request that ends with tool output: that output, all of the
// last step's, becomes a note with its reason, `why`; the mail and the reminders on it stay. False:
// the request ends with something else, and nothing changed.
bool leave_out_last_output(provider::Messages& history, std::string_view why);

// What survives every compaction word for word: a judged run's rules, the goal, the done-when list,
// the judge's last gaps, the plan, what is done, the run's PRs and the todo list (docs/idea/03 §
// Compaction). Of a conversation, the line at work alone.
// NOLINTBEGIN(readability-redundant-member-init): designated initializers may omit fields
struct Pins {
    std::string goal{};

    // NOLINTEND(readability-redundant-member-init)
    std::vector<std::string> done_when{};
    std::vector<std::string> gaps{};
    std::vector<tools::TodoItem> todo{};
    std::string brief{};               // at a hand-over: what the next phase starts from
    std::string plan_dir{};            // the run's plan, the memory of a long run; empty = none
    std::string plan_status{};         // its status.yml, read again at this compaction
    std::vector<std::string> checks{}; // how the run's checks stand, a row each
    std::string done{};                // per-directory diffstat since the run started
    std::vector<std::string> ledger{}; // ledger_line() of each of the run's PRs
    // What the user typed while the run went on: part of the goal, and where they differ, it wins.
    std::vector<std::string> user_lines{};
    // The user's answers to `ask` (`Q: … A: …`), from the run's start on.
    std::vector<std::string> decisions{};
    std::string rules{};   // run_rules(): they stood in the prompt that the summary replaces
    std::string message{}; // the plain line at work, which is no goal

    [[nodiscard]] bool empty() const {
        return rules.empty() && goal.empty() && message.empty() && user_lines.empty() &&
               decisions.empty() && todo.empty() && brief.empty() && plan_dir.empty() &&
               checks.empty() && done.empty() && ledger.empty();
    }

    [[nodiscard]] std::string render() const;
    // The goal as the judge reads it, then the lines the user typed meanwhile, which win over it.
    [[nodiscard]] std::string goal_with_user_lines() const;
};

// What of a tool result outlives it, joined by newlines; empty when nothing does. The lines the
// user typed, as render_mail wrote them onto it, are part of the goal; the rules of a directory
// hold as long as the work there. Of a result that the model never read, every reminder on it.
[[nodiscard]] std::string lasting_in(std::string_view text, bool was_read = true);
// How the rules of the directory a call touched begin, in a reminder behind its result.
inline constexpr std::string_view kPathRules = "Instructions for this path:\n";

// What a compaction pins beyond the goal, asked again at every one: a long run's plan, the work
// done and its PRs change between compactions, and a stale pin misleads more than none.
class Progress {
public:
    Progress() = default;
    Progress(const Progress&) = delete;
    Progress& operator=(const Progress&) = delete;
    Progress(Progress&&) = delete;
    Progress& operator=(Progress&&) = delete;
    virtual ~Progress() = default;

    // Fills plan_dir, plan_status, checks, done and ledger. A failing probe leaves its pin empty.
    virtual boost::asio::awaitable<void> fill(Pins& pins) = 0;
};

// The run's own progress, from git and the ledger, never from what a model says.
class RunProgress final : public Progress {
public:
    struct Sources {
        std::function<std::string()> plan_dir{}; // relative to the root; empty = no plan
        std::function<std::string()> start{};    // the commit the run started from; empty = unknown
        const PrLedger* ledger = nullptr;
        std::function<boost::asio::awaitable<std::vector<std::string>>()> checks{}; // Pins::checks
    };

    RunProgress(Shell& shell, std::filesystem::path root, Sources sources)
        : shell_(shell), root_(std::move(root)), sources_(std::move(sources)) {}

    boost::asio::awaitable<void> fill(Pins& pins) override;

private:
    Shell& shell_;
    std::filesystem::path root_;
    Sources sources_;
};

inline constexpr std::size_t kPlanStatusMaxBytes = 4096;
inline constexpr std::size_t kDiffstatMaxDirs = 25;

// `git diff --numstat` output as one line per directory (three levels deep at most), the most
// churned first: `- src/lol/agent/: 4 files, +320 -41`. Past kDiffstatMaxDirs, one line says how
// many more. Empty when nothing changed.
[[nodiscard]] std::string diffstat_by_dir(std::string_view numstat);

// What a model with this window (0 = unknown) keeps verbatim: a quarter of it at most, so the
// summary, the prompt and the reply fit beside it.
[[nodiscard]] constexpr std::int64_t verbatim_budget(std::int64_t window) {
    return window > 0 ? std::min(kKeepVerbatimTokens, window / 4) : kKeepVerbatimTokens;
}

// Keeps `replaced`, the messages that a compaction takes out of `agent`'s history, where the agent
// can read them word for word. Returns how it finds them ("history.txt in your scratchpad"), empty
// when they are nowhere: that costs the summary its line about them, never the compaction.
using KeepReplaced = std::function<boost::asio::awaitable<std::string>(
    std::string agent, provider::Messages replaced)>;

class Compactor {
public:
    // `prompt` = prompts/compact.md; `model` = the compact role's model; `input_budget` = the
    // tokens that model takes in, 0 = its window minus its output, when the model knows them.
    Compactor(Model& provider, std::string model, std::string prompt, std::int64_t input_budget = 0)
        : Compactor(
              provider,
              [m = std::move(model)] { return std::vector<std::string>{m}; },
              std::move(prompt),
              input_budget) {}

    // `model` is asked before each summary: the first writes it, the rest stand in, in order,
    // when it fails (stream_through). `keep_replaced` is called once a compaction is sure of what
    // it replaces; empty: the messages are gone.
    Compactor(Model& provider,
              std::function<std::vector<std::string>()> model,
              std::string prompt,
              std::int64_t input_budget = 0,
              KeepReplaced keep_replaced = {},
              std::function<const config::Scrubber*()> scrubber = {})
        : provider_(provider)
        , model_(std::move(model))
        , prompt_(std::move(prompt))
        , input_budget_(input_budget)
        , keep_replaced_(std::move(keep_replaced))
        , scrubber_(std::move(scrubber)) {}

    // Step 2: the summary call, sent as the last message of the full history (a cache hit) or,
    // past the compact model's input budget, one call per part that fits and then one that merges
    // their summaries; then history = summary + pins + the last `keep` tokens verbatim, with their
    // stale usage readings dropped. A summary cut at the output limit is asked again once, shorter.
    // `like` = the agent's own request without its messages (Agent::request_shape): on the same
    // model the summary sends the same system, tools and thinking, so the history before it is a
    // cache read; on another model nothing of it is cached, so no cache mark is sent.
    // `on_switch`: told when another model of the list stands in (failover_notice).
    // `as_sent`: the history before results were elided for this compaction, while the vendor has
    // it cached: the same model reads it for the summary, ten times cheaper than the rewritten one,
    // less the last exchange (no request has sent that) when `keep` holds it; empty: `history`.
    // `whole`: the history before results were elided for this compaction, cached or not: what
    // KeepReplaced gets of it. Empty: `history`.
    [[nodiscard]] boost::asio::awaitable<std::expected<void, Failure>>
    summarise(provider::Messages& history,
              const provider::Request& like,
              const Pins& pins,
              std::int64_t keep = kKeepVerbatimTokens,
              OnSwitch on_switch = {},
              provider::Messages as_sent = {},
              provider::Messages whole = {});

    // Between runs, with no agent: only the system prompt is known.
    [[nodiscard]] boost::asio::awaitable<std::expected<void, Failure>>
    summarise(provider::Messages& history,
              std::string_view system,
              const Pins& pins,
              std::int64_t keep = kKeepVerbatimTokens);

    // When no summary could be written: the function of that name below, on a history whose
    // messages are kept first. `whole` as for summarise().
    [[nodiscard]] boost::asio::awaitable<void> pin_without_summary(provider::Messages& history,
                                                                   std::string agent,
                                                                   const Pins& pins,
                                                                   std::int64_t keep,
                                                                   std::string why,
                                                                   provider::Messages whole = {});

private:
    // One summary request; asked again once, concise, when the reply was cut at its limit.
    boost::asio::awaitable<std::expected<std::string, Failure>>
    ask(provider::Request req, const std::vector<std::string>& models, const OnSwitch& on_switch);

    Model& provider_;
    std::function<std::vector<std::string>()> model_;
    std::string prompt_;
    std::int64_t input_budget_;
    KeepReplaced keep_replaced_;
    // The keys lol knows, as they are now: the history goes to another model without them.
    std::function<const config::Scrubber*()> scrubber_;
};

// When no summary could be written: history = a note saying why + pins + the last `keep` tokens
// verbatim. Compaction never ends a run; the plan, status.yml and git log hold what is dropped, and
// the messages themselves stand in `kept_in` (KeepReplaced's answer; empty: they are gone).
void pin_without_summary(provider::Messages& history,
                         const Pins& pins,
                         std::int64_t keep,
                         std::string_view why,
                         std::string_view kept_in = {});

// The tokens from the last reply on: what it asked for, the results and the mail with them. No
// request has carried those to the model yet, so as a `keep` this loses nothing unread.
[[nodiscard]] std::int64_t last_exchange_tokens(const provider::Messages& history);

// Index of the first message kept verbatim: the tail worth at most `budget` tokens, starting at
// a user message that is not a bare tool result or at an assistant message, so no tool call is
// split from its result. history.size() = nothing fits.
[[nodiscard]] std::size_t verbatim_tail_start(const provider::Messages& history,
                                              std::int64_t budget = kKeepVerbatimTokens);

} // namespace lol::agent
