#include "lol/guards/by_name.hpp"

#include "lol/guards/git.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <utility>

namespace lol::guards {

bool holds_variable(std::string_view word) {
    return word.find_first_of("$`") != std::string_view::npos;
}

namespace {

// `$@`, `${*}`, `"${@:2}"`: all arguments.
bool all_arguments(std::string_view word) {
    return word.starts_with("$@") || word.starts_with("$*") || word.starts_with("${@") ||
           word.starts_with("${*");
}

// `$2`, `${2}` → 2; 0 for any other word.
std::size_t argument(std::string_view word) {
    const std::size_t open = word.starts_with("${") ? 2 : 1;
    const bool one = word.starts_with('$') && word.size() == 2 * open &&
                     std::isdigit(static_cast<unsigned char>(word[open])) != 0;
    return one ? static_cast<std::size_t>(word[open] - '0') : 0;
}

// Index of git's subcommand in `w`; 0: it is no git call, or has none.
std::size_t subcommand(const Words& w) {
    const auto g = git_call(w, {});
    return g ? w.size() - g->args.size() - 1 : 0;
}

bool is_shell(std::string_view word) {
    static constexpr std::array<std::string_view, 5> kShells{"bash", "sh", "zsh", "dash", "ksh"};
    return std::ranges::contains(kShells, basename(word));
}

// A word for a line that is read again, where a variable in it is one still.
std::string again(std::string_view word) {
    if (!holds_variable(word)) {
        return shell_word(word);
    }
    std::string out = "\"";
    for (const char c : word) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

std::string line_of(const Words& words) {
    std::string out;
    for (const auto& word : words) {
        out += again(word) + " ";
    }
    return out;
}

Words by_blanks(const std::string& text) {
    std::istringstream words(text);
    return {std::istream_iterator<std::string>(words), {}};
}

} // namespace

bool positional(std::string_view word) {
    return all_arguments(word) || argument(word) > 0;
}

ByName by_name(const Words& w,
               std::string_view inner,
               bool in_function,
               const std::function<Variables::Filled(std::string_view)>& filled) {
    // Unknown, a program may be git: those that these follow are.
    static constexpr std::array<std::string_view, 8> kGits{
        "checkout", "restore", "reset", "clean", "switch", "stash", "push", "worktree"};
    ByName out;
    if (w.empty()) {
        return out;
    }
    inner = inner.substr(0, inner.find_last_not_of(" \n") + 1);
    if (inner.starts_with('$') && !inner.starts_with("$(") && !positional(inner) &&
        inner.find_first_of(" \t\n;&|<>") == std::string_view::npos) {
        if (auto held = filled(inner); !held.cut) { // `CMD="rm x"; eval "$CMD"`
            out.lines = std::move(held.values);
        }
        return out;
    }
    const auto at = holds_variable(w.front()) ? 0 : subcommand(w);
    const std::string_view word = w[at];
    if (!holds_variable(word) || (in_function && positional(word))) {
        return out;
    }
    const auto from = [&](std::size_t k) { return w.begin() + static_cast<std::ptrdiff_t>(k); };
    const auto held = filled(word);
    if (held.cut) {
        if (at == 0 && w.size() > 1 && std::ranges::contains(kGits, w[1])) {
            Words git{"git"};
            git.insert(git.end(), from(1), w.end());
            out.lines.push_back(line_of(git));
        }
        out.unseen = at > 0 || positional(word);
        return out;
    }
    for (const auto& value : held.values) {
        Words words(w.begin(), from(at));
        std::ranges::move(by_blanks(value), std::back_inserter(words));
        words.insert(words.end(), from(at + 1), w.end());
        out.lines.push_back(line_of(words));
    }
    return out;
}

void Runners::note(const std::string& function, const Words& command) {
    const Words run(command.begin() + static_cast<std::ptrdiff_t>(command_index(command)),
                    command.end());
    if (run.empty()) {
        return;
    }
    const bool lines = run.front() == "eval" || is_shell(run.front());
    if (run.front() == "shift") {
        bodies_[function].shifts = true;
    } else if (positional(run.front()) || positional(run[subcommand(run)]) ||
               (lines && std::ranges::any_of(run, positional))) {
        auto& runs = bodies_[function].runs;
        if (!std::ranges::contains(runs, run)) { // the line may be read for each place
            runs.push_back(run);
        }
    }
}

void Runners::learn(const Parsed& parsed) {
    Blocks<int> blocks;
    std::vector<int> places;
    std::string function;
    for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
        const auto& w = parsed.commands[at];
        const auto word = std::ranges::find(w, "function");
        if (parsed.brackets[at].contains("()") && at > 0 && !parsed.commands[at - 1].empty()) {
            function = parsed.commands[at - 1].back(); // `run() {`
        } else if (word != w.end() && std::next(word) != w.end()) {
            function = *std::next(word); // `function run {`
        }
        blocks.enter(parsed, at, places);
        if (blocks.in_function()) {
            note(function, w);
            for (const auto& inside : simple_commands(parsed.inside[at])) { // `out="$("$@")"`
                note(function, inside);
            }
        }
    }
}

std::vector<std::string> Runners::called(const Words& w) const {
    constexpr std::size_t kShifted = 8; // a label or two stand before what is run
    std::vector<std::string> out;
    const auto body = w.empty() ? bodies_.end() : bodies_.find(w.front());
    if (body == bodies_.end()) {
        return out;
    }
    for (const auto& run : body->second.runs) {
        const bool any = body->second.shifts || std::ranges::any_of(run, [](std::string_view word) {
                             return word.starts_with("${@:"); // `"${@:2}"`
                         });
        for (std::size_t skipped = 1; skipped < std::min(w.size(), any ? kShifted : 2); ++skipped) {
            const auto args = std::span(w).subspan(skipped);
            Words words;
            for (const auto& word : run) {
                if (all_arguments(word) && is_shell(run.front())) { // `bash -c "$*"`
                    words.push_back(line_of(Words(args.begin(), args.end())));
                } else if (all_arguments(word)) {
                    words.insert(words.end(), args.begin(), args.end());
                } else if (const auto one = argument(word); one == 0) {
                    words.push_back(word);
                } else if (one <= args.size()) {
                    words.push_back(args[one - 1]);
                }
            }
            out.push_back(line_of(words));
        }
    }
    return out;
}

} // namespace lol::guards
