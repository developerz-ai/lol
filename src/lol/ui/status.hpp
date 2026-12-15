#pragma once

#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// The always-on rows a busy dev glances at (10-ui § Status line, § Flight map) and the terminal
// title (18-fleet). Pure: a RunView in, strings out. The app fills the RunView from the run.
namespace lol::ui {

enum class RunState : std::uint8_t {
    running,
    done,
    blocked, // stopped on something only a human can fix (`needs payment`)
    failed,
    paused, // out of fuel; resumes by itself
};

enum class StageState : std::uint8_t {
    ahead,
    active,
    done,
    failed,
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

// Fuel left, as the source reports it (02 § Fuel).
struct PoolFuel {
    int ready = 0;
    int total = 0;
};

struct CreditFuel {
    double usd = 0;
};

struct PercentFuel {
    int percent = 0;
};

// NOLINTBEGIN(readability-redundant-member-init)
struct PausedFuel {
    std::string resumes_at{}; // "14:05"
};

// NOLINTEND(readability-redundant-member-init)

using Fuel = std::variant<std::monostate, PoolFuel, CreditFuel, PercentFuel, PausedFuel>;

// NOLINTBEGIN(readability-redundant-member-init)
struct Cost {
    std::optional<double> usd{};           // so far; unset = unpriced: shown blank, never `$0`
    std::optional<double> projected_usd{}; // at landing; set once the run is ≥ 20 % done
    bool subscription = false;             // tokens are the headline: `2.4M tok · sub`
    std::optional<double> api_usd{};       // a subscription's list-price equivalent: `≈ $9 API`
};

// NOLINTEND(readability-redundant-member-init)

// NOLINTBEGIN(readability-redundant-member-init)
struct RunView {
    std::string project{}; // repo or directory name, for the terminal title
    std::string goal{};
    std::vector<std::string> models{}; // orchestrator first, then worker models
    std::chrono::seconds elapsed{};
    std::optional<std::chrono::seconds> eta{};
    int prs_merged = 0;
    int prs_planned = 0;
    int done = 0; // the run's todo items / status.yml slices
    int total = 0;
    std::uint64_t tokens = 0;      // main + subagents, in + out
    std::uint64_t tokens_subs = 0; // the subagents' share
    Cost cost{};
    Fuel fuel{};
    std::vector<Stage> stages{}; // empty = no flight map (not a /goal-style run)
    bool compacting = false;     // `ctx ↻`, only right before a compaction
    RunState state = RunState::running;
    std::string blocked_reason{}; // RunState::blocked: `needs payment`
};

// NOLINTEND(readability-redundant-member-init)

// ` /goal MCP + web search · opus + glm · 28m · ETA ~40m · PRs 1/4 · 2.4M tok · $3.10`, cut to
// `width` columns: the goal shrinks first, then the least useful fields drop.
[[nodiscard]] std::string status_line(const RunView& run, std::size_t width, const Style& style);

// ` spec ✓ ── plan ✓ ── build ━━━━━━░░░ ── ship ○   ETA ~40m · PRs 3 left · 2.4M tok · ~$3.10`.
// Empty when the run has no stages.
[[nodiscard]] std::string flight_map(const RunView& run, std::size_t width, const Style& style);

// The terminal title: `lol · sales · build 60% · ~40m · 3 PRs · ~$3`, `✓ lol · sales · done`.
[[nodiscard]] std::string title(const RunView& run);

// A progress bar of `cells` cells: `━━━━━━░░░`.
[[nodiscard]] std::string bar(int done, int total, std::size_t cells);

// Pace ETA: items left × EWMA of the time per finished item; nothing until one item finishes.
class PaceEta {
public:
    void finished(std::chrono::seconds took);

    [[nodiscard]] std::optional<std::chrono::seconds> per_item() const;
    [[nodiscard]] std::optional<std::chrono::seconds> eta(int items_left) const;

private:
    std::optional<double> ewma_seconds_;
};

// Projected cost at landing: cost so far ÷ progress, smoothed; nothing below 20 % progress.
class CostProjection {
public:
    void update(double usd_so_far, double progress);

    [[nodiscard]] std::optional<double> projected() const { return smoothed_; }

private:
    std::optional<double> smoothed_;
};

} // namespace lol::ui
