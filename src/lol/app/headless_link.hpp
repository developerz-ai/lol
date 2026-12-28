#pragma once

#include "lol/app/json_events.hpp"
#include "lol/app/link.hpp"
#include "lol/app/title.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace lol::app {

class RunBoard;
class Session;

// The host of a link where nobody sits (`lol -p`), as the desk is the REPL's: it tells the link
// where the run is, and the run gets what `in` brings. A line belongs to the run that works, main
// reads it at its next step; an Esc ends the run, and lol with it. Any thread. It goes before the
// session does.
class HeadlessLink {
public:
    HeadlessLink(Link& link, Session& session, RunBoard& board);
    HeadlessLink(const HeadlessLink&) = delete;
    HeadlessLink& operator=(const HeadlessLink&) = delete;
    HeadlessLink(HeadlessLink&&) = delete;
    HeadlessLink& operator=(HeadlessLink&&) = delete;
    // Where the link's bye() has not been said, lol was taken away: a signal, an exception.
    ~HeadlessLink();

    // The run of `line` starts, or with `adds` the open one goes on with it.
    void begin(const std::string& line, bool adds);
    // Every second of a run: where it is, and the lines there was no room for.
    void tick();
    void pulse(const JsonEvents::Pulse& pulse);

    // An Esc came through the link.
    [[nodiscard]] bool stopped() const { return stopped_; }

    // The run is over: what it has not read is kept for `lol -c`. lol can take long to leave
    // (nobody reads its stdout), so what comes from here on is still heard, and told that nobody
    // reads it.
    void close();

    // How the run ended, for the event and for state.json.
    struct End {
        RunState state = RunState::done;
        std::string reason{};
        std::optional<LinkNow::Ask> ask{};
    };

    // The last word; `in` is read no further.
    void ended(End end, std::string_view report);

private:
    void hear_locked();
    void enter(std::string_view text);
    void tell_locked();

    Link& link_;
    Session& session_;
    RunBoard& board_;
    std::atomic<bool> stopped_{false};

    std::mutex lines_mutex_; // one line after the other, from the link's thread and tick()
    bool over_ = false;      // close() was called
    // Behind those main has not read: taken all the same, so that an Esc after them is heard.
    std::deque<std::string> held_;
    std::size_t held_bytes_ = 0;

    std::mutex state_mutex_;
    std::string goal_;
    std::optional<std::chrono::system_clock::time_point> started_at_;
    std::optional<End> end_; // unset: a run works
};

} // namespace lol::app
