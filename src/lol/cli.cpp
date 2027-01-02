#include "lol/cli.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/tools/near.hpp"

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
#include <vector>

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

struct Flag {
    std::string_view name;
    std::string_view brief{}; // the short form, if it has one
    bool takes_value = false; // `--model=x` is `--model x`
};

constexpr std::array<Flag, 11> kFlags{{
    {.name = "--print", .brief = "-p"},
    {.name = "--continue", .brief = "-c"},
    {.name = "--resume", .brief = "-r", .takes_value = true},
    {.name = "--model", .brief = "-m", .takes_value = true},
    {.name = "--worktree", .brief = "-w", .takes_value = true},
    {.name = "--json"},
    {.name = "--max-cost", .takes_value = true},
    {.name = "--max-turns", .takes_value = true},
    {.name = "--width", .takes_value = true},
    {.name = "--version", .brief = "-v"},
    {.name = "--help", .brief = "-h"},
}};

const Flag* flag_of(std::string_view arg) {
    const auto* it = std::ranges::find_if(
        kFlags, [arg](const Flag& f) { return f.name == arg || (!arg.empty() && f.brief == arg); });
    return it == kFlags.end() ? nullptr : it;
}

// `--flag=value` → {"--flag", "value"}; anything else → {arg, nullopt}.
std::pair<std::string_view, std::optional<std::string_view>> split_value(std::string_view arg) {
    const auto eq = arg.find('=');
    if (!arg.starts_with("--") || eq == std::string_view::npos) {
        return {arg, std::nullopt};
    }
    return {arg.substr(0, eq), arg.substr(eq + 1)};
}

bool all_digits(std::string_view word) {
    return !word.empty() && std::ranges::all_of(word, [](char c) { return c >= '0' && c <= '9'; });
}

// Could be a server's: `router.example.com`, `localhost:8080`, `https://…`. A word is none.
bool is_address(std::string_view word) {
    return word.starts_with("http://") || word.starts_with("https://") ||
           word.starts_with("localhost") ||
           (word.find_first_of(".:") < word.size() - 1 && !word.starts_with('.'));
}

bool is_word(std::string_view text) {
    return std::ranges::all_of(
        text, [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); });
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
    Subcommand{.name = "connect",
               .usage = "usage: lol connect <url> [profile]",
               .help = R"(usage: lol connect <url> [profile]

  lol connect router.example.com        sign in to a router: open the link it prints,
                                        in any browser, and approve. That is all
  lol connect router.example.com work   the same, as the profile "work". Several
                                        routers, a profile each: mix their models in
                                        words, "workers gpt from work"

  Run it again for a new key: it takes the old one's place. A provider that has no
  sign-in is asked for its key. Saved to ~/.lol/config.toml, mode 0600.
)"},
    Subcommand{.name = "init", .usage = "usage: lol init [url]", .help = R"(usage: lol init [url]

  lol init        add providers (URL + key), pick the default model; run it again to
                  change or remove one
  lol init <url>  the one at that address, asking for its name and the default model;
                  a router: lol connect <url>, which asks nothing

  Saved to ~/.lol/config.toml, mode 0600.

  A key in the environment needs no init: ANTHROPIC_API_KEY, OPENAI_API_KEY,
  OPENROUTER_API_KEY, ZAI_API_KEY.
)"},
    Subcommand{.name = "models",
               .usage = "usage: lol models [profile]",
               .help = R"(usage: lol models [profile]

  lol models              every provider/model ref, one per line; on a terminal with
                          the price of a million tokens, in and out
  lol models work         only the providers of profile "work"
  lol models | grep glm   find a name for -m or /model

  How old each list is goes to stderr.
)"},
    Subcommand{
        .name = "use", .usage = "usage: lol use [profile]", .help = R"(usage: lol use [profile]

  lol use           the profiles, each with its model; * marks the one in use
  lol use work      new sessions, in every repo, start on profile "work":
                    on its last model, else its strongest coding model

  A profile is the part before the dot of a provider's name: [work.router].
  The start of its name is enough. An open session keeps its model.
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

// What people type for a command, as other CLIs name it too, and the command.
constexpr std::array<std::pair<std::string_view, std::string_view>, 12> kCommands{{
    {"init", "lol init"},
    {"connect", "lol connect <url>"},
    {"models", "lol models"},
    {"use", "lol use"},
    {"update", "lol update"},
    {"bug", "lol bug"},
    {"login", "lol connect <url>"},
    {"upgrade", "lol update"},
    {"help", "lol -h"},
    {"version", "lol -v"},
    {"resume", "lol -r"},
    {"continue", "lol -c"},
}};

// What the nearest of `choices` ({name, what to say}) to `word` says: one typo off in a short word,
// two in a longer one. Empty: nothing is near.
std::string meant(std::string_view word,
                  std::span<const std::pair<std::string_view, std::string_view>> choices) {
    std::size_t limit = word.size() < 6 ? 1 : 2;
    std::string_view best;
    for (const auto& [name, says] : choices) {
        const auto typos = tools::near_distance(word, name, limit);
        if (typos && (best.empty() || *typos < limit)) {
            limit = *typos;
            best = says;
        }
    }
    return std::string{best};
}

std::unexpected<ParseError> unknown_flag(std::string_view arg) {
    std::string guess;
    if (arg.starts_with("--")) {
        std::vector<std::pair<std::string_view, std::string_view>> choices;
        for (const auto& flag : kFlags) {
            choices.emplace_back(flag.name.substr(2), flag.name);
        }
        for (const auto& command : kCommands) { // `lol --update`
            if (subcommand(command.first) != nullptr) {
                choices.push_back(command);
            }
        }
        guess = meant(arg.substr(2), choices);
    } else {
        for (const char c : arg.substr(1)) { // `-pc`
            const auto one = std::string{"-"} + c;
            if (flag_of(one) == nullptr) {
                guess.clear();
                break;
            }
            guess += (guess.empty() ? "" : " ") + one;
        }
    }
    return std::unexpected(ParseError{
        guess.empty() ? std::format("unknown flag {} (lol -h)", arg)
                      : std::format("unknown flag {}: did you mean {}? (lol -h)", arg, guess)});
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
            if (rest.front().starts_with("--")) {
                return usage_error(sub, std::format("has no flag {}", rest.front()));
            }
            return Models{.profile = std::string{rest.front()}};
        }
        return usage_error(sub, "takes at most one profile name");
    }
    if (sub.name == "use") {
        if (!rest.empty() && rest.front().starts_with("--")) {
            return usage_error(sub, std::format("has no flag {}", rest.front()));
        }
        return Use{.profile = std::string{rest.empty() ? std::string_view{} : rest.front()}};
    }
    if (sub.name == "connect") {
        if (rest.empty() || rest.size() > 2 ||
            std::ranges::any_of(rest, [](auto word) { return word.starts_with('-'); })) {
            return usage_error(sub,
                               "takes a URL, and a profile if you like (when it is your prompt: "
                               "lol -- connect …)");
        }
        return Init{.url = std::string{rest.front()},
                    .connect = true,
                    .profile = std::string{rest.size() == 2 ? rest.back() : std::string_view{}}};
    }
    if (rest.size() > 1 || (rest.size() == 1 && rest.front().starts_with('-'))) { // init
        return usage_error(sub, "takes one URL, no flags");
    }
    return Init{.url = std::string{rest.empty() ? std::string_view{} : rest.front()}};
}

// The one word of a command line, `modles` or `help`, is a command that lol does not have, not a
// goal: sent to a model it would be a paid run. A second word makes it a prompt, and `/init` is the
// REPL's. `flags`: some stand before it or behind it, where `models` is no command either.
std::optional<ParseError> no_command(std::string_view word, bool flags) {
    const auto command = word.empty() || !is_word(word) ? "" : meant(word, kCommands);
    if (command.empty()) {
        return std::nullopt;
    }
    return ParseError{
        flags ? std::format("{0} beside a flag is no command: did you mean {1}?\n"
                            "fix: {1}, or, when it is your prompt, -- before it: -- {0}",
                            word,
                            command)
              : std::format("no command {0}: did you mean {1}?\n"
                            "fix: {1}, or, when it is your prompt: lol -- {0}",
                            word,
                            command)};
}

std::expected<Command, ParseError> parse_run(std::span<const std::string_view> args) {
    Run run;
    bool words_only = false; // after a `--`
    for (std::size_t i = 0; i < args.size(); ++i) {
        // Not a structured binding: the lambda below captures both.
        const auto split = split_value(args[i]);
        const std::string_view arg = split.first;
        const std::optional<std::string_view> attached = split.second;
        if (const auto* known = flag_of(arg);
            attached && (known == nullptr || !known->takes_value)) {
            return known == nullptr ? unknown_flag(arg)
                                    : std::unexpected(ParseError{
                                          std::format("{} takes no value (lol -h)", arg)});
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
            } else if (i + 1 < args.size() && all_digits(args[i + 1])) {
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
            words_only = true;
            for (++i; i < args.size(); ++i) {
                append_word(run.prompt, args[i]);
            }
        } else if (arg.starts_with('-') && arg.size() > 1) {
            return unknown_flag(arg);
        } else {
            append_word(run.prompt, arg);
        }
    }
    if (run.json && !run.headless) {
        return std::unexpected(ParseError{"--json needs -p"});
    }
    // A script's prompt is never guessed at, and in a session taken up again a word is an answer.
    if (!run.headless && !words_only && run.resume.empty()) {
        if (auto wrong = no_command(run.prompt, args.size() > 1)) {
            return std::unexpected(std::move(*wrong));
        }
    }
    run.prompt = valid_text(run.prompt, run.notice);
    return run;
}

} // namespace

std::expected<Command, ParseError> parse(std::span<const std::string_view> args) {
    if (!args.empty()) {
        // `lol use tabs in the Makefile` is the prompt it was before there was a `use`, and
        // `lol connect the form to the API` the one it was before `connect`.
        const bool prompt = (args.front() == "use" && args.size() > 2) ||
                            (args.front() == "connect" && args.size() > 2 && !is_address(args[1]));
        if (const auto* sub = subcommand(args.front()); sub != nullptr && !prompt) {
            return parse_subcommand(*sub, args.subspan(1));
        }
    }
    return parse_run(args).transform_error([&args](ParseError wrong) {
        const auto words = std::ranges::find(args, "--"); // what follows is the prompt's
        wrong.json = std::find(args.begin(), words, "--json") != words;
        return wrong;
    });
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
    return out + (answers ? " -- '<answers>'" : ""); // an answer can start with a `-`
}

std::string_view help_text(std::string_view topic) {
    if (const auto* sub = subcommand(topic)) {
        return sub->help;
    }
    return R"(lol — a coding agent for the terminal: ask it, or give it a goal and walk away

Commit your own work, then start it in your project. The first time it asks for
a provider (as `lol init` does), or takes ANTHROPIC_API_KEY, OPENAI_API_KEY,
OPENROUTER_API_KEY or ZAI_API_KEY from your shell.

  lol                                  type what you want; / lists the commands
  lol "why is the checkout slow?"      answers, or does what you say, and stops
  lol "/goal make the checkout fast"   works until it is done and merged

It runs commands, pushes and merges as you, and never asks for permission.

Sessions
  lol -c | --continue     go on with the last session here
  lol -r | --resume [n]   pick a session kept here, or go on with the nth
  lol --resume=id:<n>     exactly session <n>, as a stopped run prints it
  lol -m | --model <ref>  another model: an alias, or profile/provider/model
  lol -w | --worktree <n> work in the worktree .claude/worktrees/<n>
  lol -- <prompt…>        everything after -- is the prompt, flags too

Scripts
  lol -p | --print "…"    a goal, run to done; prints the report
  lol --json              with -p: JSON event stream
  lol --max-cost <usd>    stop at this spend
  lol --max-turns <n>     stop after n model turns
  lol --width <n>         at most n subagents at once (default: by machine)
  exit: 0 done · 1 stopped · 2 config or provider · 3 budget ·
        4 needs input: answer with the command it prints

Set-up (lol <subcommand> -h says more)
  lol connect <url> [p]   sign in to a router, as profile p: one link to approve
  lol init                add, change or remove providers (URL + key)
  lol models [profile]    list the models each provider serves
  lol use [profile]       start on another profile's model, in every repo
  lol update [--pre]      update lol (--pre: to a test version too)
  lol bug [text]          write a bug report for a GitHub issue (sends nothing)
  lol -v | --version      version
  lol -h | --help         this help

Guide: https://developerz-ai.github.io/lol/guide/
)";
}

} // namespace lol::cli
