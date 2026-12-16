#include "lol/cli.hpp"

#include <charconv>
#include <cmath>
#include <format>
#include <memory>
#include <system_error>
#include <type_traits>

namespace lol::cli {

namespace {

// Joins the remaining positional words into one prompt: `lol fix the flaky test` works unquoted.
void append_word(std::string& prompt, std::string_view word) {
    if (!prompt.empty()) {
        prompt += ' ';
    }
    prompt += word;
}

// A positive number for flag `flag`; anything else (0, negative, trailing junk) is an error.
template <class T>
std::expected<T, ParseError> positive(std::string_view flag, std::string_view text) {
    T out{};
    const char* const begin = std::to_address(text.begin());
    const char* const end = std::to_address(text.end());
    const auto [ptr, ec] = std::from_chars(begin, end, out);
    bool ok = ec == std::errc{} && ptr == end && out > T{};
    if constexpr (std::is_floating_point_v<T>) {
        ok = ok && std::isfinite(out);
    }
    if (!ok) {
        return std::unexpected(
            ParseError{std::format("{} needs a positive number, got {}", flag, text)});
    }
    return out;
}

} // namespace

std::expected<Command, ParseError> parse(std::span<const std::string_view> args) {
    if (!args.empty()) {
        const auto first = args.front();
        if (first == "update") {
            if (args.size() == 1) {
                return Update{};
            }
            if (args.size() == 2 && args[1] == "--pre") {
                return Update{.pre = true};
            }
            return std::unexpected(ParseError{"lol update takes only --pre"});
        }
        if (first == "init") {
            return Init{};
        }
        if (first == "models") {
            return Models{.profile = args.size() > 1 ? std::string{args[1]} : std::string{}};
        }
        if (first == "bug") {
            if (args.size() == 2 && (args[1] == "-h" || args[1] == "--help")) {
                return Help{};
            }
            Bug bug;
            for (const auto word : args.subspan(1)) { // `lol bug -p hangs`: flags are words here
                append_word(bug.text, word);
            }
            return bug;
        }
    }

    Run run;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto arg = args[i];
        const auto value = [&]() -> std::expected<std::string, ParseError> {
            if (i + 1 >= args.size()) {
                return std::unexpected(ParseError{std::format("{} needs a value", arg)});
            }
            return std::string{args[++i]};
        };

        if (arg == "-h" || arg == "--help") {
            return Help{};
        }
        if (arg == "-v" || arg == "--version") {
            return Version{};
        }
        if (arg == "-p" || arg == "--print") {
            run.headless = true;
        } else if (arg == "--json") {
            run.json = true;
        } else if (arg == "-c" || arg == "--continue") {
            run.resume = "last";
        } else if (arg == "-m" || arg == "--model") {
            auto v = value();
            if (!v) {
                return std::unexpected(v.error());
            }
            run.model = std::move(*v);
        } else if (arg == "-r" || arg == "--resume") {
            // Optional index: only 1-4 counts as one, so `lol -r fix the bug` stays a prompt.
            const bool has_index = i + 1 < args.size() && args[i + 1].size() == 1 &&
                                   args[i + 1][0] >= '1' && args[i + 1][0] <= '4';
            run.resume = has_index ? std::string{args[++i]} : std::string{"pick"};
        } else if (arg == "-w" || arg == "--worktree") {
            auto v = value();
            if (!v) {
                return std::unexpected(v.error());
            }
            run.worktree = std::move(*v);
        } else if (arg == "--max-cost" || arg == "--max-turns" || arg == "--width") {
            auto v = value();
            if (!v) {
                return std::unexpected(v.error());
            }
            if (arg == "--max-cost") {
                auto n = positive<double>(arg, *v);
                if (!n) {
                    return std::unexpected(n.error());
                }
                run.max_cost_usd = *n;
            } else {
                // Parsed as int, the type the agent loop counts in: a value above INT_MAX is an
                // error here instead of narrowing to 0 ("no cap") later.
                auto n = positive<int>(arg, *v);
                if (!n) {
                    return std::unexpected(n.error());
                }
                (arg == "--width" ? run.width : run.max_turns) = *n;
            }
        } else if (arg == "--") {
            for (++i; i < args.size(); ++i) {
                append_word(run.prompt, args[i]);
            }
        } else if (arg.starts_with('-') && arg.size() > 1) {
            return std::unexpected(ParseError{std::format("unknown flag {} (lol -h)", arg)});
        } else {
            append_word(run.prompt, arg);
        }
    }
    if (run.json && !run.headless) {
        return std::unexpected(ParseError{"--json needs -p"});
    }
    return run;
}

std::string_view help_text() {
    return R"(lol — the coding agent CLI for busy devs

  lol [prompt]            REPL in this dir (prompt sent first if given)
  lol -p "…"              headless: run to done, print the report, exit
  lol -c                  continue the last session here
  lol -r [1-4]            resume one of the latest 4 sessions here
  lol -m <ref>            model: alias | profile/provider/model
  lol -w <name>           run in worktree .claude/worktrees/<name>
  lol --json              with -p: JSON event stream
  lol --max-cost <usd>    stop at this spend (off unless passed)
  lol --max-turns <n>     stop after n model turns (off unless passed)
  lol --width <n>         at most n subagents at once (default 6)
  lol init                add providers (url + key), pick the default model
  lol models [profile]    list models each provider serves
  lol update [--pre]      self-update from GitHub Releases (--pre: include pre-releases)
  lol bug [text]          write a bug report for a GitHub issue (sends nothing)
  lol -v                  version

In the REPL: /planx  /feature  /init  /resume  /model
)";
}

} // namespace lol::cli
