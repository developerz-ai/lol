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

    // Is the conversation still cached behind it? No vendor keeps one longer than an hour, and a
    // time to come is a clock that was set back.
    [[nodiscard]] bool
    warm(std::string_view for_model, std::uint64_t stable_now, std::int64_t now) const;

    bool operator==(const Sent&) const = default;
};

[[nodiscard]] boost::json::object to_json(const Sent& sent);
// Anything that is not what to_json() wrote is an empty one: the conversation is sent as new.
[[nodiscard]] Sent sent_from(const boost::json::value& json);

// What main is told when its system prompt keeps the environment it was sent with: the lines of
// `now` (Environment::render, under its heading) that say something else than those of `then`.
[[nodiscard]] std::string environment_news(std::string_view then, std::string_view now);

} // namespace lol::app
