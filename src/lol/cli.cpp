#include "lol/cli.hpp"

#include "lol/simd/utf8.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <system_error>
#include <type_traits>
#include <utility>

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

// The flags that take a value, long form first: `--model=x` is `--model x`.
constexpr std::array<std::pair<std::string_view, std::string_view>, 6> kValueFlags{{
    {"--model", "-m"},
    {"--worktree", "-w"},
    {"--resume", "-r"},
    {"--max-cost", ""},
    {"--max-turns", ""},
    {"--width", ""},
}};

// `--flag=value` → {"--flag", "value"}; anything else → {arg, nullopt}.
std::pair<std::string_view, std::optional<std::string_view>> split_value(std::string_view arg) {
    const auto eq = arg.find('=');
    if (!arg.starts_with("--") || eq == std::string_view::npos) {
        return {arg, std::nullopt};
    }
    return {arg.substr(0, eq), arg.substr(eq + 1)};
}

bool takes_value(std::string_view flag) {
    return std::ranges::any_of(
        kValueFlags, [flag](const auto& f) { return f.first == flag || f.second == flag; });
}

bool all_digits(std::string_view word) {
    return !word.empty() && std::ranges::all_of(word, [](char c) { return c >= '0' && c <= '9'; });
}

// `id:83`: a session by its own number, not by its place in the list.
bool names_session(std::string_view word) {
    return word.starts_with(kSessionId) && all_digits(word.substr(kSessionId.size()));
}

// Text from argv is the user's: bytes that are not UTF-8 (a Latin-1 terminal) become U+FFFD here,
// so no request and no stored message ever carries them; `notice` says so once.
std::string valid_text(std::string_view text, std::string& notice) {
    auto valid = lol::simd::valid_utf8(std::string{text});
    if (valid.size() != text.size()) {
        notice = "the prompt held bytes that are not UTF-8: each is now U+FFFD (\uFFFD)";
    }
    return valid;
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
        std::string ignored; // the report shows the text as it is kept
        bug.text = valid_text(bug.text, ignored);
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
        // Not a structured binding: the lambda below captures both.
        const auto split = split_value(args[i]);
        const std::string_view arg = split.first;
        const std::optional<std::string_view> attached = split.second;
        if (attached && !takes_value(arg)) {
            return std::unexpected(ParseError{std::format("{} takes no value (lol -h)", arg)});
        }
        // A value that is empty or another flag is a mistake, never the value: `lol -m $EMPTY
        // -p fix` would open the REPL on model "-p".
        const auto value = [&]() -> std::expected<std::string, ParseError> {
            std::string_view v;
            if (attached) {
                v = *attached;
            } else if (i + 1 < args.size()) {
                v = args[++i];
            }
            if (v.empty() || v.starts_with('-')) {
                return std::unexpected(ParseError{
                    v.empty() ? std::format("{} needs a value", arg)
                              : std::format("{} needs a value, got the flag {}", arg, v)});
            }
            return std::string{v};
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
            // Optional index: a number is always one (`lol -r 5` never becomes a paid prompt "5");
            // whether that session exists is the session's to say. A word stays the prompt.
            std::string_view index;
            if (attached) {
                index = *attached;
            } else if (i + 1 < args.size() &&
                       (all_digits(args[i + 1]) || names_session(args[i + 1]))) {
                index = args[++i];
            }
            if (index.empty()) {
                if (attached) {
                    return std::unexpected(ParseError{"--resume= needs a session number"});
                }
                run.resume = "pick";
            } else {
                const bool by_id = index.starts_with(kSessionId);
                auto n = positive<std::int64_t>(arg, index.substr(by_id ? kSessionId.size() : 0));
                if (!n) {
                    return std::unexpected(n.error());
                }
                run.resume = (by_id ? std::string{kSessionId} : "") + std::to_string(*n);
            }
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
    run.prompt = valid_text(run.prompt, run.notice);
    return run;
}

std::string next_command(const Run& run, bool answers, std::int64_t session) {
    if (session <= 0) {
        return {};
    }
    auto out = std::format("lol -p --resume={}{}", kSessionId, session);
    out += run.json ? " --json" : "";
    if (!run.worktree.empty()) {
        // A name with a blank or a quote in it is no git branch: the shell needs no quotes here.
        out += " -w " + run.worktree;
    }
    if (run.max_cost_usd) {
        out += std::format(" --max-cost {}", *run.max_cost_usd);
    }
    if (run.max_turns) {
        out += std::format(" --max-turns {}", *run.max_turns);
    }
    if (run.width) {
        out += std::format(" --width {}", *run.width);
    }
    return out + (answers ? " '<answers>'" : "");
}

std::string_view help_text(std::string_view topic) {
    if (const auto* sub = subcommand(topic)) {
        return sub->help;
    }
    return R"(lol — the coding agent CLI for busy devs

  lol [prompt]            REPL in this dir (prompt sent first if given)
  lol -p "…"              headless: run to done, print the report, exit
  lol -c                  continue the last session here
  lol -r [n]              resume a session kept here (the week's, then the latest 4)
  lol --resume=id:<n>     resume exactly session <n>, as a stopped run prints it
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
  4 needs input: it stopped to ask; answer with the command it prints

In the REPL: /planx  /feature  /init  /resume  /model
)";
}

} // namespace lol::cli
