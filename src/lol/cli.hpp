#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace lol::cli {

// `lol -h`, or `lol <subcommand> -h`: `topic` names the subcommand, empty for the whole CLI.
struct Help {
    std::string topic;
};

struct Version {};

struct Update {
    bool pre = false; // --pre: consider pre-releases
};

// `lol init [url]`, and `lol connect <url> [profile]`.
struct Init {
    std::string url;       // of the one provider to add, or to give a new key; empty: the menu
    bool connect = false;  // asks nothing but the sign-in
    std::string profile{}; // it goes in there; empty: named after its host
};

struct Models {
    std::string profile;
};

struct Use {
    std::string profile; // or the start of its name; empty: show the profiles
};

struct Bug {
    std::string text; // what went wrong; may be empty
};

// The REPL (`lol [prompt]`) and headless runs (`lol -p prompt`) share one shape.
struct Run {
    std::string prompt;
    std::string model; // -m: alias | profile/provider/model; empty = the persistent default
    // -c: "last"; -r: "pick", or "2" for the 2nd latest session here; --resume=id:83: "id:83",
    // exactly that one.
    std::string resume;
    std::string worktree;
    // Caps for scripts that want them; off unless passed (docs/idea/03-agent-loop.md).
    std::optional<double> max_cost_usd;
    std::optional<std::int64_t> max_turns;
    std::optional<std::int64_t> width; // concurrent subagents; unset = set by the machine
    bool headless = false;
    bool json = false;
    // One line for stderr when parse() changed the prompt (bytes that are not UTF-8 replaced with
    // U+FFFD); empty otherwise. main prints it before the run.
    std::string notice;
};

using Command = std::variant<Help, Version, Update, Init, Models, Use, Bug, Run>;

struct ParseError {
    std::string message;
    bool json = false; // of a run with --json: whoever reads its events gets the last one, `done`
};

[[nodiscard]] std::expected<Command, ParseError> parse(std::span<const std::string_view> args);

// What stands before a session's own number in `--resume=id:83`.
inline constexpr std::string_view kSessionId = "id:";

// The command that goes on with a headless run started as `run`, with the caps and the worktree it
// had: `lol -p --resume=id:83 --max-cost 5`. It names the run's own session, whatever ran since.
// `answers`: it stopped to ask, and its answers go in the place of `<answers>`. The model is the
// session's, so it is not named. Empty without a session (0): it was never saved, and any
// other command would go on with another run.
[[nodiscard]] std::string next_command(const Run& run, bool answers, std::int64_t session);

// The help for `topic` (a subcommand name), or for the whole CLI when it is empty or unknown.
[[nodiscard]] std::string_view help_text(std::string_view topic = {});

} // namespace lol::cli
