#pragma once

#include "lol/agent/ports.hpp"
#include "lol/provider/message.hpp"
#include "lol/tools/state.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <functional>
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

inline constexpr std::int64_t kLongWindow = 800'000;
inline constexpr std::int64_t kKeepVerbatimTokens = 20'000;
inline constexpr std::size_t kElideAfterTurns = 10;
// A hand-over compacts from here on; below, the summary costs more than it saves (contracts § 11).
inline constexpr std::int64_t kHandOverTokens = 50'000;

// Tokens at which this window compacts; nullopt = never (`off`).
[[nodiscard]] std::optional<std::int64_t>
compact_threshold(const CompactPolicy& policy, std::int64_t window, std::int64_t max_output);

// History size in tokens: the last reported usage plus ~4 bytes/token for what came after.
[[nodiscard]] std::int64_t estimate_tokens(std::span<const provider::Message> history);

// Step 1, no model call: tool results older than the last `keep_turns` assistant turns become
// `[elided: <tool> <first line>]`. Returns how many were elided. When any were, every usage
// reading is dropped: those counted the old text, so estimate_tokens falls back to bytes.
std::size_t elide_old_tool_output(std::vector<provider::Message>& history,
                                  std::size_t keep_turns = kElideAfterTurns);

// What survives every compaction word for word: the goal, the done-when list, the judge's last
// gaps and the todo list (docs/idea/03 § Compaction).
// NOLINTBEGIN(readability-redundant-member-init): designated initializers may omit fields
struct Pins {
    std::string goal{};

    // NOLINTEND(readability-redundant-member-init)
    std::vector<std::string> done_when{};
    std::vector<std::string> gaps{};
    std::vector<tools::TodoItem> todo{};
    std::string brief{}; // at a hand-over: what the next phase starts from

    [[nodiscard]] bool empty() const { return goal.empty() && todo.empty() && brief.empty(); }

    [[nodiscard]] std::string render() const;
};

// What a model with this window (0 = unknown) keeps verbatim: a quarter of it at most, so the
// summary, the prompt and the reply fit beside it.
[[nodiscard]] constexpr std::int64_t verbatim_budget(std::int64_t window) {
    return window > 0 ? std::min(kKeepVerbatimTokens, window / 4) : kKeepVerbatimTokens;
}

class Compactor {
public:
    // `prompt` = prompts/compact.md; `model` = the compact role's model; `input_budget` = the
    // tokens that model takes in, 0 = its window minus its output, when the model knows them.
    Compactor(Model& provider, std::string model, std::string prompt, std::int64_t input_budget = 0)
        : Compactor(
              provider, [m = std::move(model)] { return m; }, std::move(prompt), input_budget) {}

    // `model` is asked before each summary.
    Compactor(Model& provider,
              std::function<std::string()> model,
              std::string prompt,
              std::int64_t input_budget = 0)
        : provider_(provider)
        , model_(std::move(model))
        , prompt_(std::move(prompt))
        , input_budget_(input_budget) {}

    // Step 2: the summary call, sent as the last message of the full history (a cache hit) or,
    // past the compact model's input budget, of the newest part that fits; then history =
    // summary + pins + the last `keep` tokens verbatim, with their stale usage readings dropped.
    [[nodiscard]] boost::asio::awaitable<std::expected<void, Failure>>
    summarise(std::vector<provider::Message>& history,
              std::string_view system,
              const Pins& pins,
              std::int64_t keep = kKeepVerbatimTokens);

private:
    Model& provider_;
    std::function<std::string()> model_;
    std::string prompt_;
    std::int64_t input_budget_;
};

// The tokens from the last reply on: what it asked for, the results and the mail with them. No
// request has carried those to the model yet, so as a `keep` this loses nothing unread.
[[nodiscard]] std::int64_t last_exchange_tokens(std::span<const provider::Message> history);

// Index of the first message kept verbatim: the tail worth at most `budget` tokens, starting at
// a user message that is not a bare tool result or at an assistant message, so no tool call is
// split from its result. history.size() = nothing fits.
[[nodiscard]] std::size_t verbatim_tail_start(std::span<const provider::Message> history,
                                              std::int64_t budget = kKeepVerbatimTokens);

} // namespace lol::agent
