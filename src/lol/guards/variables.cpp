#include "lol/guards/variables.hpp"

#include "lol/guards/shell.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <sstream>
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
constexpr std::string_view kNumbers = "LOL_NUMBERS"; // `$(seq $a $b)`: any number, or nothing

using Names = std::set<std::string, std::less<>>;

constexpr std::size_t kMostTexts = 256; // that a name is followed through, or a word
constexpr std::size_t kLongest = 4096;  // of a text: no path is longer

// What stands for `$(seq …)`. Only of plain numbers it is sure that one is printed, and none below
// 0. nullopt: an option says how they look.
std::optional<std::string> numbers(std::string_view args) {
    std::vector<std::uint64_t> plain;
    std::istringstream words{std::string(args)};
    bool sure = true;
    for (std::string word; words >> word;) {
        if (word == "-w") {
            continue; // with zeros before them
        }
        if (word.starts_with('-') && word.find_first_of("$.0123456789") != 1) {
            return std::nullopt;
        }
        std::uint64_t value = 0;
        const char* const end = word.data() + word.size();
        sure = std::from_chars(word.data(), end, value).ptr == end && sure;
        plain.push_back(value);
    }
    const bool upwards = plain.size() == 1 ? plain[0] > 0
                         : plain.size() == 2
                             ? plain[0] <= plain[1]
                             : plain.size() == 3 && plain[1] > 0 && plain[0] <= plain[2];
    return sure && upwards ? std::string(kNumber) : std::format("${{{}}}", kNumbers);
}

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
        return numbers(asks.substr(program.size()));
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

// The names that a word has the shell fill in.
struct Reads {
    Names all{};
    Names bare{};  // where one that nobody set is nothing: `$x`, but not `${x:-y}`
    Names given{}; // it sets them if nobody did: `${x:=y}`
};

void names_read(std::string_view word, Reads& reads) {
    for (auto at = word.find('$'); at != word.npos; at = word.find('$', at + 1)) {
        const bool braced = word.substr(at + 1).starts_with('{');
        const auto rest = word.substr(at + (braced ? 2 : 1));
        const auto name = rest.substr(
            0, static_cast<std::size_t>(std::ranges::find_if_not(rest, named) - rest.begin()));
        if (name.empty()) {
            continue;
        }
        auto then = rest.substr(name.size());
        then.remove_prefix(then.starts_with(':') ? 1 : 0);
        reads.all.emplace(name);
        if (!braced || then.empty() || !std::string_view("-=+?").contains(then[0])) {
            reads.bare.emplace(name);
        } else if (then[0] == '=') {
            reads.given.emplace(name);
        }
    }
}

// The names that `words` give a value: `S=x`.
Names names_given(std::span<const std::string> words) {
    Names out;
    for (const auto& word : words | std::views::filter(is_assignment)) {
        out.insert(word.substr(0, word.find('=')));
    }
    return out;
}

// The names that `w`, whose program is word `i`, gives one from there on, or takes it from.
Names names_set(const Words& w, std::size_t i) {
    static constexpr std::array<std::string_view, 4> kGive{
        "export", "readonly", "local", "declare"};
    static constexpr std::array<std::string_view, 4> kFill{"read", "mapfile", "readarray", "unset"};
    const std::string_view name = i < w.size() ? std::string_view(w[i]) : std::string_view();
    if ((name == "for" || name == "select") && i + 1 < w.size()) {
        return {w[i + 1]};
    }
    if (std::ranges::contains(kFill, name)) {
        return {w.begin(), w.end()};
    }
    // `S=x make` gives it to that command alone.
    return name.empty() || std::ranges::contains(kGive, name) ? names_given(w) : Names{};
}

// Is command `at` in a list that goes into the background as a whole (`S=x && y &`), a shell of its
// own?
bool in_background(const Parsed& parsed, std::size_t at) {
    while (at < parsed.links.size() && parsed.links[at] != Link::next &&
           parsed.links[at] != Link::background) {
        ++at;
    }
    return at < parsed.links.size() && parsed.links[at] == Link::background;
}

// The names that a line sets, but reads where it may not have done so yet: `[ -d x ] && D=x; rm
// -rf "out/$D"`, `rm $F; F=x`. When a function runs nobody knows here: a name that it reads or
// sets counts as read early, but not as one that may be nothing.
Reads read_early(const Parsed& parsed, const std::filesystem::path& cwd) {
    static constexpr std::array<std::string_view, 6> kOnlyLook{
        "echo", "printf", "test", "[", "[[", "case"};
    // A bit for each name, by its number: a long line copies very many of these. One that gets no
    // number any more counts as not set yet.
    using Sure = std::bitset<kMostTexts>;
    std::map<std::string, std::size_t, std::less<>> numbered;
    const auto is_set = [&numbered](const Sure& sure, const std::string& name) {
        const auto at = numbered.find(name);
        return at != numbered.end() && sure.test(at->second);
    };
    Blocks<Sure> blocks;
    std::vector<Sure> here(1); // what is set for sure by now, on each way that may lead here
    std::vector<Sure> stayed;  // and on the one where the `&&` before it did not go on
    Sure behind;               // what is set until the `&` that this list ends in
    Reads early;
    Names all;
    Names called;        // set in a function
    bool goes_on = true; // nothing before the next `&&` can fail: `cd <a directory> && S=x`
    for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
        const auto before = at > 0 ? parsed.links[at - 1] : Link::next;
        if (before != Link::and_then) {
            here.insert(here.end(), stayed.begin(), stayed.end());
            stayed.clear();
            goes_on = before == Link::next || before == Link::background;
        }
        blocks.enter(parsed, at, here, stayed);
        auto sure = here.front();
        for (const auto& way : here) {
            sure &= way;
        }
        const auto& w = parsed.commands[at];
        const auto i = command_index(w);
        const bool looks = i < w.size() && std::ranges::contains(kOnlyLook, w[i]);
        if (!looks || !parsed.inside[at].empty()) {
            Reads read;
            for (std::size_t k = 0; k < w.size(); ++k) {
                if (parsed.expands[at][k]) {
                    names_read(w[k], read);
                }
            }
            for (const auto& name : read.all) {
                if (!is_set(sure, name)) {
                    early.all.insert(name);
                    if (read.bare.contains(name) && !blocks.in_function()) {
                        early.bare.insert(name);
                    }
                }
            }
        }
        const auto set = names_set(w, i);
        all.merge(names_given(std::span(w).first(i)));
        all.insert(set.begin(), set.end());
        if (blocks.in_function()) {
            called.insert(set.begin(), set.end());
        }
        const bool opens = parsed.brackets[at].contains('(') ||
                           std::ranges::contains(std::span(w).first(std::min(i + 1, w.size())),
                                                 Block::opens,
                                                 block_word);
        if (!opens && before == Link::and_then && !goes_on) {
            stayed.push_back(sure);
        }
        std::error_code ec;
        const auto to = cd_to(w, cwd);
        goes_on = goes_on && !opens &&
                  ((i == w.size() && !parsed.cut[at] && parsed.inside[at].empty()) ||
                   (to && std::filesystem::is_directory(*to, ec)));
        if (opens || (before != Link::or_else && before != Link::pipe && !parsed.pipes(at))) {
            for (const auto& name : set) {
                if (numbered.size() == kMostTexts && !numbered.contains(name)) {
                    continue;
                }
                const auto bit = numbered.try_emplace(name, numbered.size()).first->second;
                if (!sure.test(bit) && in_background(parsed, at)) {
                    behind.set(bit);
                }
                sure.set(bit);
            }
        }
        if (parsed.links[at] == Link::background) {
            sure &= ~behind;
            behind.reset();
        }
        here.assign(1, sure);
    }
    std::erase_if(early.all, [&](const std::string& name) { return !all.contains(name); });
    std::erase_if(early.bare, [&](const std::string& name) { return called.contains(name); });
    return early;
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
    // What such a name held before the line, or nothing.
    const auto early = read_early(parsed, cwd);
    for (const auto& name : early.all) {
        auto held = value_of(name, cwd);
        if (known_.contains(name) || (held.values.empty() && !early.bare.contains(name))) {
            continue;
        }
        if (held.values.empty()) {
            held = {.values = {""}};
        }
        add(name, std::move(held));
    }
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
            if (word.contains("${") && word.contains('=')) {
                Reads reads;
                names_read(word, reads);
                for (const auto& given : reads.given) {
                    learned(given, unknown); // `: "${S:=x}"`
                }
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
    static constexpr std::array<std::string_view, 6> kNumeric{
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
    if (std::ranges::contains(kNumeric, name)) {
        return {.values = {std::string(kNumber)}};
    }
    if (name == kNumbers) {
        return {.values = {std::string(kNumber), "-" + std::string(kNumber), ""}};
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
            if (then.starts_with(':')) {
                then.remove_prefix(1);
                if (!more.cut && (then.starts_with('-') || then.starts_with('?'))) {
                    std::erase(more.values, ""); // of an empty one the shell makes the other
                }
            }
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
