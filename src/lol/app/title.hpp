#pragma once

#include <cstdint>
#include <functional>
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
    done,    // finished; the report is out
    blocked, // the only human stop: something that spends money
    stopped, // stopped with a reason (Esc, ladder exhausted, error)
};

struct TitleState {
    std::string repo; // the repo (or dir) name
    RunState state = RunState::idle;
    std::string stage; // "plan", "build", "gate", "ship"… (empty: none shown)
    std::optional<int> percent;
    std::optional<std::int64_t> eta_s;
    int prs_left = 0;
    std::string reason; // for blocked / stopped: "needs payment"
};

// `lol · treasury · build 60% · ~25m · 2 PRs` / `✓ lol · treasury · done` /
// `⏸ lol · site · needs payment`.
[[nodiscard]] std::string title_text(const TitleState& state);

// OSC 0 (icon + window title) with control characters stripped from `text`.
[[nodiscard]] std::string osc_title(std::string_view text);

// True when entering `to` from `from` deserves a bell: done, blocked or stopped, once.
[[nodiscard]] bool rings_bell(RunState from, RunState to);

// Writes the title (and the bell) through `write`, only when something changed. Off when the
// output is not a terminal or TERM=dumb: titles are escape codes, noise in a pipe.
class TitleWriter {
public:
    using Write = std::function<void(std::string_view)>;
    TitleWriter(Write write, bool enabled);

    void update(const TitleState& state);
    // Leaves the window with a neutral title on exit.
    void reset();

private:
    Write write_;
    bool enabled_;
    std::string last_;
    RunState last_state_ = RunState::idle;
};

} // namespace lol::app
