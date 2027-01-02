#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The progress pulse (10-ui § Progress pulse): every ~10 minutes, a four-line answer to "how far,
// how long, how many PRs", written by the cheap `compact` model from run state (never from the
// main agent's context). This file owns the state → prompt variables, the reply parser, the ETA
// clamp, the schedule and the rendering; the app owns the model call.
namespace lol::ui {

// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct PrState {
    int number = 0;
    std::string state{}; // open · waits for review · asked to merge · merged · closed
};

// NOLINTEND(readability-redundant-member-init)

// NOLINTBEGIN(readability-redundant-member-init)
struct PulseSnapshot {
    std::string goal{};
    std::vector<std::pair<std::string, bool>> done_when{};                // item, met
    std::vector<std::pair<std::string, std::string>> todo{};              // item, status
    std::vector<PrState> prs{};                                           // PRs this run opened
    std::vector<std::pair<std::string, std::string>> agents{};            // name, current action
    std::vector<std::string> recent{};                                    // recent tool lines
    std::chrono::seconds elapsed{};                                       // since the run started
    std::vector<std::pair<std::string, std::chrono::seconds>> finished{}; // item, how long it took
};

// NOLINTEND(readability-redundant-member-init)

// The `{{placeholder}}` values for prompts/pulse.md: goal, done_when, todo, prs, agents, recent,
// elapsed, pace. Every value is one line of plain text.
using PromptVars = std::vector<std::pair<std::string, std::string>>;
[[nodiscard]] PromptVars pulse_vars(const PulseSnapshot& snapshot);

// What changed since the last pulse is judged on this: done-when, todo, PRs, finished items.
[[nodiscard]] std::uint64_t fingerprint(const PulseSnapshot& snapshot) noexcept;

// NOLINTBEGIN(readability-redundant-member-init)
struct Pulse {
    std::string done{};
    std::string now{};
    std::string next{};
    std::optional<std::chrono::minutes> eta{};   // the model's estimate (after the clamp)
    std::optional<std::chrono::minutes> range{}; // its ±
};

// NOLINTEND(readability-redundant-member-init)

// Parses the model's four lines (`done …`, `now …`, `next …`, `ETA ~45 min (±15) · …`). Order and
// case are free, blank lines and code fences ignored. Missing a line → Code::invalid.
[[nodiscard]] std::expected<Pulse, Error> parse_pulse(std::string_view reply);

// Clamps the model's ETA to [0.5×, 2×] of the pace ETA. With no pace, as nothing is finished yet,
// there is none: what a model then guesses was off by up to 18 times (`?`, as the status line).
[[nodiscard]] Pulse clamp_eta(Pulse pulse, std::optional<std::chrono::seconds> pace);

// NOLINTBEGIN(readability-redundant-member-init)
struct PulseTotals {
    std::uint64_t tokens = 0;
    std::uint64_t tokens_subs = 0;
    std::optional<double> cost_usd{};
    bool cost_estimated = false; // part of it is lol's own count: `~$0.84`
};

// NOLINTEND(readability-redundant-member-init)

// ```
// ── 21:40 · 32 min in ─────────────────────────────
// done    net client + SSE parser merged (#12)
// now     provider: openai-chat tool-call assembly
// next    agent loop, then UI
// ETA     ~45 min (±15) · PRs 1 merged / 2 opened · 1 open · 214k tok (subs 52k) · $0.84
// ```
// PR counts come from the snapshot (the truth), not from the model's line. No `done` text: no row.
[[nodiscard]] std::vector<std::string> render_pulse(const Pulse& pulse,
                                                    const PulseSnapshot& snapshot,
                                                    const PulseTotals& totals,
                                                    std::string_view clock_hm,
                                                    std::size_t width,
                                                    const Style& style);

// When to pulse: every `every` of run time, never in the first `every`, and never twice in a row
// with nothing new.
class PulseSchedule {
public:
    explicit PulseSchedule(std::chrono::seconds every = std::chrono::minutes{10}) noexcept
        : every_(every), next_(every) {}

    // True when a pulse is due now. Passing a mark consumes it whether or not it pulses.
    [[nodiscard]] bool due(std::chrono::seconds elapsed, std::uint64_t fingerprint) noexcept;

private:
    std::chrono::seconds every_;
    std::chrono::seconds next_;
    std::optional<std::uint64_t> last_;
};

} // namespace lol::ui
