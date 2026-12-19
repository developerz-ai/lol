#include "lol/cli.hpp"

#include <algorithm>
#include <array>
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

bool is_help(std::string_view arg) {
    return arg == "-h" || arg == "--help";
}

// The subcommands: their name, the arguments they take, and what `lol <name> -h` prints.
struct Subcommand {
    std::string_view name;
    std::string_view usage; // `usage: …` line, also the tail of every argument error
    std::string_view help;  // the whole of `lol <name> -h`
};

constexpr std::array kSubcommands{
    Subcommand{.name = "init", .usage = "usage: lol init", .help = R"(usage: lol init

  Add providers (URL + key) and pick the default model.
  Saved to ~/.lol/config.toml, mode 0600; run it again to change or remove one.

  A key in the environment needs no init: ANTHROPIC_API_KEY, OPENAI_API_KEY,
  OPENROUTER_API_KEY, ZAI_API_KEY.
)"},
    Subcommand{.name = "models",
               .usage = "usage: lol models [profile]",
               .help = R"(usage: lol models [profile]

  lol models              every provider/model ref, one per line
  lol models work         only the providers of profile "work"
  lol models | grep glm   find a name for -m or /model

  How old each list is goes to stderr.
)"},
    Subcommand{
        .name = "update", .usage = "usage: lol update [--pre]", .help = R"(usage: lol update [--pre]

  lol update          the latest release, when it is newer
  lol update --pre    pre-releases too

  The signed SHA256SUMS are checked before this binary is replaced.
)"},
    Subcommand{.name = "bug", .usage = "usage: lol bug [text]", .help = R"(usage: lol bug [text]

  lol bug                  a report: version, system, models, recent runs, log lines
  lol bug "hangs on exit"  the same, with what went wrong

  Keys and home paths are taken out. Nothing is sent: attach it to a new issue.
)"},
};

const Subcommand* subcommand(std::string_view name) {
    const auto* it = std::ranges::find(kSubcommands, name, &Subcommand::name);
    return it == kSubcommands.end() ? nullptr : it;
}

std::unexpected<ParseError> usage_error(const Subcommand& sub, std::string_view what) {
    return std::unexpected(ParseError{std::format("{} {}\n{}", sub.name, what, sub.usage)});
}

std::expected<Command, ParseError> parse_subcommand(const Subcommand& sub,
                                                    std::span<const std::string_view> rest) {
    if (sub.name == "bug") {
        if (rest.size() == 1 && is_help(rest.front())) {
            return Help{.topic = std::string{sub.name}};
        }
        Bug bug;
        for (const auto word : rest) { // `lol bug -p hangs`: flags are words here
            append_word(bug.text, word);
        }
        return bug;
    }
    if (std::ranges::any_of(rest, is_help)) {
        return Help{.topic = std::string{sub.name}};
    }
    if (sub.name == "update") {
        if (rest.empty()) {
            return Update{};
        }
        if (rest.size() == 1 && rest.front() == "--pre") {
            return Update{.pre = true};
        }
        return usage_error(sub, "takes only --pre");
    }
    if (sub.name == "models") {
        if (rest.empty()) {
            return Models{};
        }
        if (rest.size() == 1) { // `-work` is a profile name TOML allows too
            return Models{.profile = std::string{rest.front()}};
        }
        return usage_error(sub, "takes at most one profile name");
    }
    if (!rest.empty()) { // init
        return usage_error(sub, "takes no arguments");
    }
    return Init{};
}

} // namespace

std::expected<Command, ParseError> parse(std::span<const std::string_view> args) {
    if (!args.empty()) {
        if (const auto* sub = subcommand(args.front())) {
            return parse_subcommand(*sub, args.subspan(1));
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

        if (is_help(arg)) {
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

std::string_view help_text(std::string_view topic) {
    if (const auto* sub = subcommand(topic)) {
        return sub->help;
    }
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
  lol --width <n>         at most n subagents at once (default: by machine)
  lol init                add providers (url + key), pick the default model
  lol models [profile]    list models each provider serves
  lol update [--pre]      self-update from GitHub Releases (--pre: include pre-releases)
  lol bug [text]          write a bug report for a GitHub issue (sends nothing)
  lol -v                  version
  lol <subcommand> -h     help for init, models, update or bug

Exit codes of -p: 0 done · 1 stopped · 2 config or provider · 3 budget ·
  4 needs input: it stopped to ask; answer with lol -c -p "<answers>"

In the REPL: /planx  /feature  /init  /resume  /model
)";
}

} // namespace lol::cli
