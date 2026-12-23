#pragma once

#include "lol/app/check_list.hpp"
#include "lol/app/tool_facts.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

// A shell call as RunFacts saw it end, for those who measure (Stopwatch, RepoWatch). Views into the
// call and its result.
struct EndedCall {
    std::string_view line;
    std::string_view result; // `exit=0 (65012 ms)`, then what it printed
    std::chrono::system_clock::time_point since{};
    bool beside = false; // somebody else was at work in its checkout
    std::vector<std::pair<CheckFact, CheckList::Ran>> checks{};
    // Names a directory of the line from the repository's root, as in check_facts().
    std::function<std::string(const std::string&)> shown{};
};

// How long the command itself ran, without its wait for a heavy slot; nullopt: the result does not
// say.
[[nodiscard]] std::optional<std::chrono::milliseconds> time_of(std::string_view result);

// `65 s`, `2.3 s`, `0.2 s`.
[[nodiscard]] std::string in_seconds(std::chrono::milliseconds took);

// The one command of a line that can take long: `cd app && time make deps 2>&1 | tail -5` →
// `cd app && make deps`. The time of the line is its time.
struct LoneCommand {
    std::string name;
    std::string program;       // `make`
    std::optional<int> exit{}; // unset: the line hides it
};

// nullopt: there is none, or more than one.
[[nodiscard]] std::optional<LoneCommand> lone_command(const EndedCall& call);

} // namespace lol::app
