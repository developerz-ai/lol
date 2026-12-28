#pragma once

// What stood before main's conversation when it was last sent. The vendor's cache holds the
// conversation behind exactly that, and Claude's signed thinking is taken back behind nothing else:
// a run that goes on with the conversation, in this lol or after a resume, sends the same.

#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace lol::app {

struct Sent {
    std::string model;        // the ref it went to; empty = nobody knows, and nothing here counts
    std::uint64_t stable = 0; // hash of the system prompt's cached part
    std::string tail;         // the environment behind that part (agent::split_volatile)
    std::string told;         // the environment main was told of since; empty = none
    std::uint64_t prefix = 0; // agent::Agent::prefix()
    std::int64_t at = 0;      // when, agent::wall_clock_ns()
    std::string prompt{};     // the cached part itself; empty = only its hash is known
    // The same as main knows it, with what it was told since. Empty = main was never told anything:
    // also after a summary, which keeps the newest messages, it is what they may say.
    std::string known{};

    // Is the conversation still cached behind it? No vendor keeps one longer than an hour, and a
    // time to come is a clock that was set back.
    [[nodiscard]] bool warm(std::string_view for_model, std::int64_t now) const;

    // Of a conversation that is not, or no longer, what the vendor has: nothing of it is cached,
    // but what main was told of its prompt it was told.
    [[nodiscard]] Sent uncached() const;

    bool operator==(const Sent&) const = default;
};

// `prompt` and `known` go along only once main was told something: until then a resume finds the
// text in the files, and a session's row stays small, as every list of sessions reads it.
[[nodiscard]] boost::json::object to_json(const Sent& sent);
// Anything that is not what to_json() wrote is an empty one: the conversation is sent as new.
[[nodiscard]] Sent sent_from(const boost::json::value& json);

// What main knows of its prompt's cached part while a run works.
struct MainKnows {
    std::string known;  // Sent::known
    std::string queued; // the same once main took the reminders that wait for it; empty: none do

    // What the next change is told against; empty: its prompt says it all.
    [[nodiscard]] const std::string& latest() const { return queued.empty() ? known : queued; }

    // An Esc can end the run, and lol with it, before they reach main: known only once `drained`.
    void took(bool drained);
};

// What main is told when its system prompt keeps the environment it was sent with: the lines of
// `now` (Environment::render, under its heading) that say something else than those of `then`.
[[nodiscard]] std::string environment_news(std::string_view then, std::string_view now);

// How the conversation goes on when the files make `now` of the prompt's cached part.
struct GoOn {
    bool behind = false; // the prompt it was sent with; else `now`
    std::string news;    // what main is told first; empty: nothing
};

// `warm`: Sent::warm(). `cached`: tokens of the last request that the vendor still has, 0 = none.
[[nodiscard]] GoOn go_on(const Sent& sent, std::string_view now, bool warm, std::int64_t cached);

} // namespace lol::app
