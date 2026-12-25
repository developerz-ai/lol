#pragma once

#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The always-on rows a busy dev glances at (10-ui § Status line, § Flight map). Pure: a RunView in,
// strings out. The app fills the RunView from the run.
namespace lol::ui {

enum class StageState : std::uint8_t {
    ahead,
    active,
    done,
};

// One flight-map stage: spec · plan · merged · build · ship (small tasks: build · ship).
// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct Stage {
    std::string name{};
    StageState state = StageState::ahead;
    int done = 0; // progress inside the stage (build: slices), shown as a bar when total > 0
    int total = 0;
};

// NOLINTEND(readability-redundant-member-init)

// NOLINTBEGIN(readability-redundant-member-init)
struct Cost {
    std::optional<double> usd{};           // so far; unset = unpriced: shown blank, never `$0`
    std::optional<double> projected_usd{}; // at landing; set once the run is ≥ 20 % done
    bool estimated = false; // part of it is lol's own count (a reply cut off or stopped): `~$3.10`
};

// NOLINTEND(readability-redundant-member-init)

// NOLINTBEGIN(readability-redundant-member-init)
struct RunView {
    std::string goal{};
    bool plain = false;                // a plain line, or no run yet: nothing has an ETA
    std::vector<std::string> models{}; // orchestrator first, then worker models
    std::string effort{};              // how much main's model thinks: `high`; empty = its default
    std::chrono::seconds elapsed{};
    std::optional<std::chrono::seconds> eta{};
    std::optional<std::chrono::seconds> eta_range{}; // ±; a wide one shows from when to when
    int prs_merged = 0;
    int prs_opened = 0;
    int done = 0; // the run's todo items
    int total = 0;
    std::uint64_t tokens = 0;      // main + subagents, in + out + cached
    std::uint64_t tokens_subs = 0; // the subagents' share
    Cost cost{};
    std::string fuel{};          // what the provider says is left: `82% left`, `OR $41 left`
    std::string resumes_at{};    // out of fuel until then: "14:05"
    bool stalled = false;        // nobody works until fuel or a provider is back: no spinner
    std::string waits_for{};     // providers that are down: "openrouter since 14:05"
    std::vector<Stage> stages{}; // empty = no flight map (nothing built or planned yet)
    bool compacting = false;     // `ctx ↻`, only right before a compaction
};

// NOLINTEND(readability-redundant-member-init)

// ` /goal MCP + web search · opus + glm · 28m · ETA ~40m · PRs 1/4 · 2.4M tok · $3.10`, cut to
// `width` columns: the goal shrinks first, then the least useful fields drop.
[[nodiscard]] std::string status_line(const RunView& run, std::size_t width, const Style& style);

// ` opus · 214k tok · $0.84`: the status line of an idle REPL, the model and what the session spent
// so far, cut to `width` columns like status_line. `run.models` names the model.
[[nodiscard]] std::string idle_line(const RunView& run, std::size_t width, const Style& style);

// ` spec ✓ ── plan ✓ ── build ━━━━━━░░░ ── ship ○   ETA ~40m · PRs 1/4 · 2.4M tok · ~$3.10`.
// Empty when the run has no stages.
[[nodiscard]] std::string flight_map(const RunView& run, std::size_t width, const Style& style);

// The rows of a run: the flight map when it has one, and the status line, which then leaves out
// what the map says (ETA, PRs, tokens, cost, fuel): each fact once, and more room for the goal.
// With `now` the status line begins with a spinner, one cell that turns every 100 ms while the run
// works: it stands for nothing but that, so a run that waits for fuel or a provider has none.
[[nodiscard]] std::vector<std::string>
run_rows(const RunView& run,
         std::size_t width,
         const Style& style,
         std::optional<std::chrono::steady_clock::time_point> now = std::nullopt);

// ` ⏸ paused · <goal> · your next line continues it, /clear drops it`: Esc stopped the run and
// nothing is sent until the user types.
[[nodiscard]] std::string paused_line(std::string_view goal, std::size_t width, const Style& style);

// A progress bar of `cells` cells: `━━━━━━░░░`.
[[nodiscard]] std::string bar(int done, int total, std::size_t cells);

// Projected cost at landing: cost so far ÷ progress, smoothed; nothing below 20 % progress.
class CostProjection {
public:
    void update(double usd_so_far, double progress);

    [[nodiscard]] std::optional<double> projected() const { return smoothed_; }

private:
    std::optional<double> smoothed_;
};

} // namespace lol::ui
