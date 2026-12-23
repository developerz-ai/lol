#pragma once

#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The agent rows under the status line, the full agent table, and tool lines (10-ui § Layout).
namespace lol::ui {

enum class AgentState : std::uint8_t {
    working, // ●
    waiting, // ◐ on another agent or a build
    done,    // ✓ stays 30 s, then folds into the status line's token total
    failed,  // ✗ stays until the run ends: a failure is worth seeing
};

// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
// How an entrant of a race stands: several models on one item, each graded by a command.
struct RaceStand {
    enum class Is : std::uint8_t { racing, grading, green, red, out }; // out: no result

    Is is = Is::racing;
    std::string text{}; // green: `0.21 s`; red: `exit 1`; out: why
    // racing, once another one is green: when its time is up.
    std::optional<std::chrono::steady_clock::time_point> until{};
    std::size_t place = 0; // from 1, once the race is over
};

struct AgentRow {
    std::string name{};
    AgentState state = AgentState::working;
    std::string action{}; // its current action in a few words
    std::chrono::seconds elapsed{};
    std::uint64_t tokens = 0;
    std::optional<std::chrono::steady_clock::time_point> finished_at{}; // done/failed: when

    // The full ref: a row shows `provider/model[window]` (the provider without its profile, the
    // model's last part), the table (Ctrl-T) all of it.
    std::string model{};
    std::uint64_t context_window = 0; // the model's, in tokens; 0 = unknown, no brackets
    double out_tps = 0; // output tokens/s of its last reply over that reply's stream; 0 = unknown

    // In a race this stands in the place of the action. `finished_at` is then the last time it
    // changed, so the row stays long enough to be read.
    std::optional<RaceStand> race{};

    // The full table (Ctrl-T) only.
    std::uint64_t tokens_in = 0;
    std::uint64_t tokens_out = 0;
    std::uint64_t tokens_cached = 0;
    std::optional<double> cost_usd{};
};

// NOLINTEND(readability-redundant-member-init)

inline constexpr std::size_t kPanelMaxRows = 8;
inline constexpr std::chrono::seconds kDoneLinger{30};

// True when a done row has lingered past 30 s and leaves the panel.
[[nodiscard]] bool folded(const AgentRow& row, std::chrono::steady_clock::time_point now) noexcept;

// One line per live agent (≤ 8), then `+N more` when there are more.
[[nodiscard]] std::vector<std::string> panel(std::span<const AgentRow> rows,
                                             std::chrono::steady_clock::time_point now,
                                             std::size_t width,
                                             const Style& style);

// Every agent with model, tokens in/out/cached and cost: the Ctrl-T table.
[[nodiscard]] std::vector<std::string>
agent_table(std::span<const AgentRow> rows, std::size_t width, const Style& style);

inline constexpr std::size_t kQueueMaxRows = 3;

// Messages typed while the agent works, waiting for its next tool boundary (06 § queues): shown
// under the prompt, newest last, `+N more` past three.
[[nodiscard]] std::vector<std::string>
queued_rows(std::span<const std::string> queued, std::size_t width, const Style& style);

// A tool call that reaches the scrollback: it failed or changed state.
// NOLINTBEGIN(readability-redundant-member-init)
struct ToolLine {
    bool ok = true;
    std::string name{};    // `edit`, `bash`, `PR`
    std::string summary{}; // `src/x.cpp`, `make test`, `#12 merged`: cut when the row is short
    std::string note{};    // `+12 −3`, `(exit 2)`: how it went, kept whole
    std::string output{};  // full output, shown only expanded (Ctrl-O)
    std::string diff{};    // what it changed (change_lines): shown in place of `output`
    std::string agent{};   // whose call, in its colour before the name; empty = main's
};

// NOLINTEND(readability-redundant-member-init)

// `  ✓ edit src/x.cpp +12 −3` / `  ✗ bash make test (exit 2)`.
[[nodiscard]] std::string tool_line(const ToolLine& tool, std::size_t width, const Style& style);

// One replacement as the lines of a diff, each ending in a newline: what only one side has, under
// the last line before it that both have. Several are joined with a `@@` line between them.
[[nodiscard]] std::string change_lines(std::string_view before, std::string_view after);

// The tool line, then its diff or its output indented: the first and last `max_lines / 2` lines
// with a `… N more lines` marker between when longer (Ctrl-O). A diff has its colours, also one in
// the output of a command.
[[nodiscard]] std::vector<std::string>
tool_detail(const ToolLine& tool, std::size_t width, std::size_t max_lines, const Style& style);

} // namespace lol::ui
