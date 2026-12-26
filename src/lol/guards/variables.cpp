#include "lol/guards/variables.hpp"

#include "lol/guards/shell.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

// What places_named puts into a line: variables of no shell.
constexpr std::string_view kTopLevel = "LOL_GIT_TOPLEVEL";
constexpr std::string_view kGitDir = "LOL_GIT_DIR";
constexpr std::string_view kNew = "LOL_NEW";         // kNewPlace
constexpr std::string_view kUnknown = "LOL_UNKNOWN"; // never set
constexpr std::string_view kNumber = "[0-9]*";

constexpr std::size_t kMostTexts = 256; // that a name is followed through, or a word
constexpr std::size_t kLongest = 4096;  // of a text: no path is longer

// What stands in a line for `$(asks)`. nullopt: it may be anything, or do something.
std::optional<std::string> answer(std::string_view asks) {
    using Pair = std::pair<std::string_view, std::string_view>;
    static constexpr std::array<Pair, 6> kPlaces{{
        {"pwd", "PWD"},
        {"pwd -P", "PWD"},
        {"git rev-parse --show-toplevel", kTopLevel},
        {"git rev-parse --git-dir", kGitDir},
        {"git rev-parse --absolute-git-dir", kGitDir},
        {"git rev-parse --git-common-dir", kGitDir},
    }};
    static constexpr std::array<Pair, 7> kPrograms{{
        {"mktemp", kNew},
        {"date", kUnknown},
        {"id", kUnknown},
        {"whoami", kUnknown},
        {"hostname", kUnknown},
        {"uname", kUnknown},
        {"basename", kUnknown},
    }};
    constexpr std::string_view kQuiet = "2>/dev/null";
    const auto trimmed = [](std::string_view s) {
        s.remove_prefix(std::min(s.find_first_not_of(" \t\n"), s.size()));
        return s.substr(0, s.find_last_not_of(" \t\n") + 1);
    };
    asks = trimmed(asks);
    if (asks.ends_with(kQuiet)) {
        asks = trimmed(asks.substr(0, asks.size() - kQuiet.size()));
    }
    if (asks.find_first_of("();&|<>`\n") != std::string_view::npos) {
        return std::nullopt;
    }
    const auto program = asks.substr(0, asks.find(' '));
    if (program == "seq") {
        return std::string(kNumber);
    }
    for (const auto& [said, name] : kPlaces) {
        if (asks == said) {
            return std::format("${{{}}}", name);
        }
    }
    for (const auto& [said, name] : kPrograms) {
        if (program == said) {
            return std::format("${{{}}}", name);
        }
    }
    return std::nullopt;
}

// What `name` holds for a shell that stands in `dir`: `PWD`, and those of `answer`. nullopt:
// another name, no repository, or a worktree's `.git`, a file that points elsewhere.
std::optional<std::string> place(std::string_view name, const std::filesystem::path& dir) {
    if (name == "PWD") {
        return dir.string();
    }
    if (name == kNew) {
        return std::string(kNewPlace);
    }
    if (name != kTopLevel && name != kGitDir) {
        return std::nullopt;
    }
    std::error_code ec;
    for (auto at = dir;; at = at.parent_path()) {
        const auto git = at / ".git";
        const bool whole = std::filesystem::exists(git / "HEAD", ec); // git goes past an empty one
        if (whole || std::filesystem::is_regular_file(git, ec)) {
            return name == kTopLevel ? std::optional(at.string())
                   : whole           ? std::optional(git.string())
                                     : std::nullopt;
        }
        if (at == at.parent_path()) {
            return std::nullopt;
        }
    }
}

bool named(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// Is there a `$1`, `$@` or `$?` in `word`? Parsed::expands does not tell those.
bool holds_argument(std::string_view word) {
    for (auto at = word.find('$'); at != word.npos; at = word.find('$', at + 1)) {
        const char next = at + 1 < word.size() ? word[at + 1] : '{';
        if (next != '{' && next != '(' && (!named(next) || (next >= '0' && next <= '9'))) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string places_named(std::string_view line, bool all) {
    std::string out;
    bool ticked = false; // between two backticks of another command
    // So much of the line stands behind the last one that closes: nobody looks for one there.
    const auto brackets = line.size() - (line.rfind(')') + 1); // npos + 1 is 0
    const auto ticks = line.size() - (line.rfind('`') + 1);
    while (!line.empty()) {
        auto at = line.find_first_of("$`");
        while (at != line.npos && line[at] == '$' && !line.substr(at).starts_with("$(")) {
            at = line.find_first_of("$`", at + 1);
        }
        out += line.substr(0, at);
        line.remove_prefix(std::min(at, line.size()));
        if (line.empty()) {
            break;
        }
        const std::size_t open = line.front() == '$' ? 2 : 1;
        const bool closes = line.size() - open > (open == 2 ? brackets : ticks);
        const auto close = closes ? line.find(open == 2 ? ')' : '`', open) : line.npos;
        if (const auto known = ticked || close == std::string_view::npos
                                   ? std::nullopt
                                   : answer(line.substr(open, close - open))) {
            out += *known;
            line.remove_prefix(close + 1);
            continue;
        }
        ticked = ticked != (open == 1);
        if (all && (open == 2 || ticked)) {
            out += std::format("${}", kUnknown);
        }
        out += line.substr(0, open);
        line.remove_prefix(open);
    }
    return out;
}

bool names_place(std::string_view word) {
    return word.contains("PWD") || word.contains(kTopLevel) || word.contains(kGitDir);
}

void Variables::learn(const Parsed& parsed, const std::filesystem::path& cwd) {
    // In a loop or a function `H=$S/x` may run again, after an `S=/y` behind it.
    static constexpr std::array<std::string_view, 5> kAgain{"for", "while", "until", "select", "{"};
    constexpr int kRounds = 8; // more than that a name goes through in no line that people write
    const bool again = std::ranges::any_of(parsed.commands, [](const Words& w) {
        return std::ranges::any_of(
            w, [](const auto& word) { return std::ranges::contains(kAgain, word); });
    });
    for (int round = 1; learn_once(parsed, cwd, again) && again; ++round) {
        if (round == kRounds) {
            for (auto& [name, held] : known_) {
                held = {.values = {""}, .cut = true};
            }
            return;
        }
    }
}

// Whether there was anything new.
bool Variables::learn_once(const Parsed& parsed, const std::filesystem::path& cwd, bool again) {
    static constexpr std::array<std::string_view, 4> kFill{
        "read", "mapfile", "readarray", "getopts"};
    using Place = std::optional<std::filesystem::path>; // nullopt: only the shell knows it
    std::error_code ec;
    std::vector<Place> here{std::filesystem::weakly_canonical(cwd, ec)};
    Blocks<Place> blocks;
    const Filled unknown{.values = {""}, .cut = true};
    bool grew = false;
    const auto learned = [&](const std::string& name, Filled more) {
        grew = add(name, std::move(more)) || grew;
    };
    for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
        blocks.enter(parsed, at, here);
        const auto& w = parsed.commands[at];
        const auto& expands = parsed.expands[at];
        const bool sure = here.size() == 1 && here.front() && !blocks.in_function();
        const auto dir = sure ? *here.front() : std::filesystem::path();
        const auto text = [&](std::size_t k, std::string_view word) {
            // In single quotes a `$` is one, for an `eval` to fill in: `C='rm $f'; eval "$C"`.
            const bool plain = !expands[k] && !holds_argument(word);
            if (!plain && !sure && names_place(word)) {
                return unknown;
            }
            auto out = plain ? Filled{.values = {std::string(word)}} : filled(word, dir);
            // A `$(…)` without quotes is no part of its word any more.
            out.cut = out.cut || (parsed.cut[at] && k + 1 == w.size());
            return out;
        };
        const auto i = command_index(w);
        const std::string_view name = i < w.size() ? std::string_view(w[i]) : std::string_view();
        const bool sets =
            name == "export" || name == "readonly" || name == "local" || name == "declare";
        for (std::size_t k = 0; k < (sets ? w.size() : i); ++k) {
            if (is_assignment(w[k])) { // `S=x`
                const auto eq = w[k].find('=');
                const auto own = w[k].substr(0, eq);
                const auto value = std::string_view(w[k]).substr(eq + 1);
                const bool grows = again && expands[k] && value.contains(own);
                learned(own, grows ? unknown : text(k, value));
            }
        }
        for (const auto& word : w) {
            if (const auto plus = word.find("+=");
                plus != word.npos && is_assignment(word.substr(0, plus) + "=")) {
                learned(word.substr(0, plus), unknown); // `S+=x`
            }
        }
        if ((name == "for" || name == "select") && i + 2 < w.size() && w[i + 2] == "in") {
            learned(w[i + 1], parsed.cut[at] && i + 3 == w.size() ? unknown : Filled{});
            for (std::size_t k = i + 3; k < w.size(); ++k) {
                learned(w[i + 1], text(k, w[k]));
            }
        } else if ((name == "for" || name == "select") && i + 1 < w.size()) {
            learned(w[i + 1], unknown); // `for f; do`
        } else if (std::ranges::contains(kFill, name) ||
                   (name == "printf" && i + 1 < w.size() && w[i + 1] == "-v")) {
            for (const auto& word : w) { // `while read -r f`
                learned(word, unknown);
            }
        } else if (name == "unset") {
            for (const auto& word : w) {
                learned(word, Filled{.values = {""}});
            }
        } else if (name == "cd" || name == "pushd" || name == "popd") {
            Place to;
            const Words called(w.begin() + static_cast<std::ptrdiff_t>(i), w.end());
            const auto target = cd_target(called);
            if (sure && name == "cd" && target && !target->starts_with('-') &&
                !cd_may_not_last(parsed, at) && !cd_may_be_left_out(parsed, at)) {
                const auto where = filled(*target, dir);
                const auto path = !where.cut && where.values.size() == 1
                                      ? named_dir(where.values.front(), dir)
                                      : std::nullopt;
                if (path && std::filesystem::is_directory(dir / *path, ec)) {
                    to = std::filesystem::weakly_canonical(cd_path(called, dir, *path), ec);
                }
            }
            here.assign(1, to);
        }
    }
    return grew;
}

// One more text, or some, that `name` may hold; whether it is news.
bool Variables::add(const std::string& name, Filled more) {
    const auto [at, fresh] = known_.try_emplace(name);
    auto& [values, cut] = at->second;
    if (values.size() > kMostTexts) {
        return false; // too many to follow: only the shell knows
    }
    const auto before = values.size();
    for (auto& value : more.values) {
        if (!std::ranges::contains(values, value)) {
            values.push_back(std::move(value));
        }
    }
    const bool news = fresh || values.size() > before || (more.cut && !cut);
    cut = cut || more.cut;
    if (values.size() > kMostTexts) {
        values.assign(kMostTexts + 1, "");
        cut = true;
    }
    return news;
}

Variables::Filled Variables::value_of(std::string_view name,
                                      const std::filesystem::path& dir) const {
    static constexpr std::array<std::string_view, 6> kNumbers{
        "RANDOM", "SECONDS", "UID", "EUID", "PPID", "EPOCHSECONDS"};
    if (const auto known = known_.find(name); known != known_.end()) {
        return known->second;
    }
    if (auto here = place(name, dir)) {
        return {.values = {*std::move(here)}};
    }
    if (name == "OLDPWD") {
        return {}; // lol's own, no longer the shell's
    }
    if (std::ranges::contains(kNumbers, name)) {
        return {.values = {std::string(kNumber)}};
    }
    if (const char* set = std::getenv(std::string(name).c_str()); // NOLINT(concurrency-mt-unsafe)
        set != nullptr) {
        return {.values = {set}};
    }
    return {};
}

Variables::Filled Variables::filled(std::string_view word, const std::filesystem::path& dir) const {
    Filled out{.values = {""}};
    const auto cut = [&out] {
        out.cut = true;
        return out;
    };
    while (!word.empty()) {
        const auto plain = word.substr(0, word.find_first_of("$`"));
        for (auto& value : out.values) {
            value += plain;
        }
        word.remove_prefix(plain.size());
        if (word.empty()) {
            break;
        }
        if (word.starts_with('`')) {
            return cut();
        }
        word.remove_prefix(1);
        Filled more;
        if (!word.empty() && std::string_view("$!?#").contains(word.front())) {
            more.values.emplace_back(kNumber);
            word.remove_prefix(1);
        } else {
            const bool braced = word.starts_with('{');
            word.remove_prefix(braced ? 1 : 0);
            const auto name = word.substr(
                0, static_cast<std::size_t>(std::ranges::find_if_not(word, named) - word.begin()));
            word.remove_prefix(name.size());
            // What stands behind the name: `${x}`, `${x:-y}` or `${x:?not set}`.
            auto then = word.substr(0, braced ? word.find('}') : 0);
            if (name.empty() || std::isdigit(static_cast<unsigned char>(name.front())) != 0 ||
                (braced && then.size() == word.size())) {
                return cut(); // `$(`, `$1`, `${#x}`
            }
            word.remove_prefix(braced ? then.size() + 1 : 0);
            more = value_of(name, dir);
            then.remove_prefix(then.starts_with(':') ? 1 : 0);
            if (then.starts_with('-')) {
                auto otherwise = filled(then.substr(1), dir);
                std::ranges::move(otherwise.values, std::back_inserter(more.values));
                more.cut = more.cut || otherwise.cut;
            } else if (!then.empty() && !then.starts_with('?')) {
                return cut(); // `${x%.*}`
            }
        }
        if (more.values.empty() || more.values.size() * out.values.size() > kMostTexts) {
            return cut(); // nobody set it, as far as anybody can see
        }
        const auto longest = [](const Words& texts) {
            return std::ranges::max(texts, {}, &std::string::size).size();
        };
        if (longest(out.values) + longest(more.values) > kLongest) {
            return cut(); // `b=$a$a; c=$b$b; …`
        }
        Words next;
        for (const auto& value : out.values) {
            for (const auto& behind : more.values) {
                next.push_back(value + behind);
            }
        }
        out.values = std::move(next);
        if (more.cut) {
            return cut();
        }
    }
    return out;
}

} // namespace lol::guards
