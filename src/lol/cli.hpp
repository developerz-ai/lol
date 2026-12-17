#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace lol::cli {

struct Help {};

struct Version {};

struct Update {
    bool pre = false; // --pre: consider pre-releases
};

struct Init {};

struct Models {
    std::string profile;
};

struct Bug {
    std::string text; // what went wrong; may be empty
};

// The REPL (`lol [prompt]`) and headless runs (`lol -p prompt`) share one shape.
struct Run {
    std::string prompt;
    std::string model;  // -m: alias | profile/provider/model; empty = the persistent default
    std::string resume; // -c: "last"; -r: "pick", or "1".."4" for the Nth latest session here
    std::string worktree;
    // Caps for scripts that want them; off unless passed (docs/idea/03-agent-loop.md).
    std::optional<double> max_cost_usd;
    std::optional<std::int64_t> max_turns;
    std::optional<std::int64_t> width; // concurrent subagents; unset = the default 6
    bool headless = false;
    bool json = false;
};

using Command = std::variant<Help, Version, Update, Init, Models, Bug, Run>;

struct ParseError {
    std::string message;
};

[[nodiscard]] std::expected<Command, ParseError> parse(std::span<const std::string_view> args);

[[nodiscard]] std::string_view help_text();

} // namespace lol::cli
