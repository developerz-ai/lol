#pragma once

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace lol::cli {

struct Help {};

struct Version {};

struct Update {};

struct Init {};

struct Models {
    std::string profile;
};

// The REPL (`lol [prompt]`) and headless runs (`lol -p prompt`) share one shape.
struct Run {
    std::string prompt;
    std::string model;  // -m: alias | profile/provider/model; empty = the persistent default
    std::string resume; // -c: "last"; -r: "pick", or "1".."4" for the Nth latest session here
    std::string worktree;
    bool headless = false;
    bool json = false;
};

using Command = std::variant<Help, Version, Update, Init, Models, Run>;

struct ParseError {
    std::string message;
};

[[nodiscard]] std::expected<Command, ParseError> parse(std::span<const std::string_view> args);

[[nodiscard]] std::string_view help_text();

} // namespace lol::cli
