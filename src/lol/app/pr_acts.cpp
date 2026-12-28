#include "lol/app/pr_acts.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/command_line.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

namespace lol::app {

namespace {

using Did = PrAct::Did;

// The number that `text` starts with, 0 for none.
int leading_number(std::string_view text) {
    int n = 0;
    (void)std::from_chars(text.data(), text.data() + text.size(), n); // no digits: stays 0
    return n;
}

std::string_view after(std::string_view text, std::string_view mark) {
    const auto at = text.find(mark);
    return at == text.npos ? std::string_view{} : text.substr(at + mark.size());
}

std::string_view word_of(std::string_view text) {
    return text.substr(0, text.find_first_of(" \n"));
}

// `7` or `#7`; 0 for a branch, or for what only the shell knows.
int pr_number(std::string_view operand) {
    operand.remove_prefix(operand.starts_with('#') ? 1 : 0);
    const bool digits = operand.find_first_not_of("0123456789") == operand.npos;
    return digits ? leading_number(operand) : 0;
}

// `o/r`, `github.com/o/r` and `https://github.com/o/r.git` → `o/r`; empty for what only the shell
// knows. It goes into a command, so nothing else gets through.
std::string repo_slug(std::string_view text) {
    if (const auto rest = after(text, "://"); !rest.empty()) {
        text = rest;
    }
    constexpr std::string_view kGitHub = "github.com/";
    text.remove_prefix(text.starts_with(kGitHub) ? kGitHub.size() : 0);
    text.remove_suffix(text.ends_with(".git") ? 4 : 0);
    const bool plain = text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                              "0123456789._-/") == text.npos;
    const auto slashes = std::ranges::count(text, '/');
    return plain && slashes >= 1 && slashes <= 2 && !text.starts_with('/') && !text.ends_with('/')
               ? std::string{text}
               : std::string{};
}

// The repo that `gh -R o/r …` names; nullopt when it names none, empty when only the shell knows.
std::optional<std::string> repo_named(std::span<const std::string> words) {
    for (std::size_t i = 0; i < words.size(); ++i) {
        const std::string_view word = words[i];
        for (const std::string_view with : {"--repo=", "GH_REPO="}) {
            if (word.starts_with(with)) {
                return repo_slug(word.substr(with.size()));
            }
        }
        if (word == "-R" || word == "--repo") {
            return i + 1 < words.size() ? repo_slug(words[i + 1]) : std::string{};
        }
        if (word.starts_with("-R")) {
            return repo_slug(word.substr(2));
        }
    }
    return std::nullopt;
}

// The words of a command that are no option, nor the value of one of `with_value`.
std::vector<std::string_view> operands(std::span<const std::string> words,
                                       std::span<const std::string_view> with_value) {
    std::vector<std::string_view> out;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (words[i].contains('>')) {
            i += words[i].ends_with('>') ? 1U : 0U; // `2>&1`, `> file`
        } else if (!words[i].starts_with('-')) {
            out.emplace_back(words[i]);
        } else {
            i += std::ranges::contains(with_value, words[i]) ? 1U : 0U;
        }
    }
    return out;
}

// The merge that a `gh` command asks for: `pr merge 7`, or the API's own call.
std::optional<PrAct> merge_in(std::span<const std::string> args) {
    static constexpr std::array<std::string_view, 10> kWithValue{"-b",
                                                                 "--body",
                                                                 "-F",
                                                                 "--body-file",
                                                                 "-t",
                                                                 "--subject",
                                                                 "-A",
                                                                 "--match-head-commit",
                                                                 "-R",
                                                                 "--repo"};
    const auto has = [args](std::string_view word) { return std::ranges::contains(args, word); };
    PrAct act{.did = Did::asked};
    if (starts(args, {"pr", "merge"})) {
        if (has("--disable-auto") || has("--help") || has("-h")) {
            return std::nullopt;
        }
        const auto named = operands(args.subspan(2), kWithValue);
        const auto which = named.empty() ? std::string_view{} : named.front();
        if (auto url = pull_url(which); url.number > 0) {
            act.number = url.number;
            act.repo = std::move(url.repo);
            act.named = true;
        } else {
            act.number = pr_number(which);
        }
        return act;
    }
    if (starts(args, {"api"}) && (has("PUT") || has("-XPUT") || has("--method=PUT"))) {
        for (const auto& word : args) { // repos/o/r/pulls/7/merge
            const auto rest = after(word, "/pulls/");
            if (!rest.ends_with("/merge")) {
                continue;
            }
            const auto repo = std::string_view{word}.substr(0, word.find("/pulls/"));
            act.number = pr_number(rest.substr(0, rest.find('/')));
            act.repo = repo_slug(after(repo, "repos/"));
            act.named = !repo.contains("{owner}") && !repo.contains(":owner");
            return act;
        }
    }
    return std::nullopt;
}

// Whether command `i` worked; unset when the line hides it. A code above 0 may be that of one
// behind it that `&&` joins.
std::optional<bool> worked(const LineExits& exits, std::size_t i) {
    const auto exit = exits.of(i);
    if (exit == 0) {
        return true;
    }
    return exit && exits.list_of(i).second == i + 1 ? std::optional{false} : std::nullopt;
}

constexpr std::array<std::string_view, 7> kPassOn{
    "tee", "cat", "head", "tail", "grep", "sed", "tr"};

// Whether what `gh pr create` prints, the PR's URL, went somewhere else than to the output.
bool captured(std::span<const Command> commands, std::size_t i) {
    const auto text = commands[i].text;
    return commands[i].then == Then::pipe || text.contains("$(gh ") || text.contains("`gh ") ||
           text.contains('>');
}

// `url="$(gh pr create --fill)"` is one word of an assignment, which told() does not look into.
bool creates_in_quotes(std::string_view command) {
    return command.contains("=\"$(gh pr create");
}

std::vector<PrAct> gh_acts(std::string_view line, std::string_view result) {
    const auto exit = agent::bash_exit_code(result);
    if (!exit) {
        return {};
    }
    const auto printed = printed_by(result);
    const auto commands = commands_of(line);
    const LineExits exits(commands, *exit, printed);
    const auto dirs = dirs_of(commands);

    std::vector<std::string_view> urls; // alone on a row, as `gh pr create` prints it
    for (const auto part : std::views::split(printed, '\n')) {
        const std::string_view text{part};
        if (text.starts_with("http") && !text.contains(' ') && pull_url(text).number > 0) {
            urls.push_back(text);
        }
    }

    struct Create {
        std::size_t at = 0; // in `out`
        bool failed = false;
    };

    std::vector<PrAct> out;
    std::vector<Create> creates;
    // `gh pr create && gh pr checks --watch` that ended red: nothing else on the line prints a PR's
    // URL, so one that is there tells that the create worked. Unless it names the PR in its way.
    const bool in_the_way = printed.contains("already exists");
    bool only_creates_tell = !in_the_way;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto words = words_of(commands[i].text);
        const auto args = told(words, "gh");
        const bool creates_one =
            starts(args, {"pr", "create"}) || creates_in_quotes(commands[i].text);
        auto act = creates_one ? std::optional{PrAct{}} : merge_in(args);
        // `| tee url.txt`, `| tail -1`: what it prints is what came down the pipe.
        const bool passes_on = i > 0 && commands[i - 1].then == Then::pipe && !words.empty() &&
                               std::ranges::contains(kPassOn, std::string_view{words.front()});
        only_creates_tell = only_creates_tell &&
                            (act || passes_on || starts(args, {"pr", "checks"}) ||
                             starts(words, {"cd"}) || starts(words, {"git", "add"}) ||
                             starts(words, {"git", "commit"}) || starts(words, {"git", "push"}));
        if (!act) {
            continue;
        }
        if (auto repo = repo_named(words)) {
            act->repo = std::move(*repo);
            act->named = true;
        }
        const auto ok = worked(exits, i);
        act->dir = dirs[i];
        act->sure = ok.value_or(false);
        act->command = ok ? as_written(commands, i, i) : with_what_hides(commands, i, i);
        // Without its URL on the screen, where gh prints it, nothing was opened.
        if (creates_one ? in_the_way || (urls.empty() && !captured(commands, i)) : ok == false) {
            continue;
        }
        if (creates_one) {
            creates.push_back({.at = out.size(), .failed = ok == false});
        }
        out.push_back(std::move(*act));
    }
    if (urls.size() == creates.size()) { // else which is whose is not known
        for (std::size_t n = 0; n < urls.size(); ++n) {
            auto& act = out[creates[n].at];
            if (only_creates_tell || act.sure) {
                auto url = pull_url(urls[n]);
                act.number = url.number;
                act.repo = std::move(url.repo);
                act.url = urls[n];
                act.sure = true;
                creates[n].failed = false; // the PR is there: what gh did to it after that failed
            }
        }
    }
    for (const auto& create : creates | std::views::reverse) {
        if (create.failed) {
            out.erase(out.begin() + static_cast<std::ptrdiff_t>(create.at));
        }
    }
    return out;
}

} // namespace

PullUrl pull_url(std::string_view text) {
    const auto rest = after(text, "://");
    const auto at = rest.find("/pull/");
    if (!text.starts_with("http") || at == rest.npos) {
        return {};
    }
    return {.repo = repo_slug(rest.substr(0, at)), .number = leading_number(rest.substr(at + 6))};
}

std::vector<PrAct> pr_acts(const provider::ToolCall& call, const provider::ToolResult& result) {
    const auto arg = [&call](std::string_view key) {
        const auto* v = call.args.if_contains(key);
        return v != nullptr && v->is_string() ? std::string{v->get_string()} : std::string{};
    };
    const std::string_view said = result.content;
    if (call.name == "bash") {
        return gh_acts(arg("command"), said);
    }
    if (call.name != "pr_write" || result.is_error) {
        return {};
    }
    const auto line = agent::first_line(said);
    PrAct act{.number = leading_number(after(line, "PR #"))};
    if (line.starts_with("created PR #")) {
        const auto url = word_of(after(line, " http"));
        act.url = url.empty() ? std::string{} : "http" + std::string{url};
        act.repo = pull_url(act.url).repo;
        act.base = arg("base");
        return {std::move(act)};
    }
    // "queued to merge" and an unread state are not merges yet; one past a rule is, and says which
    // before the colon: "merged (admin: …): merge sha".
    if (line.starts_with("PR #") && line.contains(": merge sha ")) {
        act.did = Did::merged;
        act.head_sha = word_of(after(line, "(head "));
        return {std::move(act)};
    }
    return {};
}

} // namespace lol::app
