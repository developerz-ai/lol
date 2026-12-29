#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace lol::app {

// The window is the dashboard (18-fleet.md): the terminal title mirrors the run's state, and
// the bell rings when the run finishes or blocks, so one glance over 40 windows is a status
// board.
enum class RunState {
    idle,    // REPL waiting for input
    working, // a turn is running
    asking,  // the picks at the start of a run wait for an answer
    paused,  // Esc: the next line continues the run
    parked,  // out of fuel, or the provider is down: goes on by itself
    done,    // finished; the report is out
    blocked, // only a person can go on: no credit, a refused key, a file lol cannot read
    stopped, // stopped with a reason (Esc, ladder exhausted, error)
};

struct TitleState {
    std::string repo{}; // the repo (or dir) name
    RunState state = RunState::idle;
    std::string stage{}; // "plan", "build", "gate", "ship"… (empty: none shown)
    std::optional<int> percent{};
    std::optional<std::chrono::seconds> eta{};
    std::optional<std::chrono::seconds> eta_range{}; // ±
    int prs_open = 0;
    std::optional<double> cost_usd{}; // unset when the price is unknown
    // blocked / stopped: why, as the report says it; parked: "resumes 14:05"; asking: "2 picks"
    std::string reason{};
};

// `lol · treasury · build 60% · ~25m · 2 PRs · ~$3` / `✓ lol · treasury · done` /
// `⏸ lol · site · resumes 14:05`.
[[nodiscard]] std::string title_text(const TitleState& state);

// What `lol -p` writes to a terminal when its run is over, which has no screen of its own: the
// title of `state`, and a bell when the run waits for a person (asking, blocked).
[[nodiscard]] std::string end_signal(const TitleState& state);

// True when entering `to` from `from` deserves a bell: done, blocked, stopped or asking, once.
[[nodiscard]] bool rings_bell(RunState from, RunState to);

} // namespace lol::app
