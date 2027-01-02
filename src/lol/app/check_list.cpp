#include "lol/app/check_list.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/bug_report.hpp"
#include "lol/app/command_line.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/ui/format.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>

namespace lol::app {

namespace {

constexpr std::size_t kKept = 50; // commands: a run of days stays bounded
constexpr std::size_t kNameLength = 80;
// PastCheck::exit of a check that was cut off, stored with the run; its `hidden_by` says after how
// long.
constexpr int kCutOff = -2;

// The shell found no such program: `python`.
bool no_program(int exit) {
    return exit == 126 || exit == 127;
}

// What a check is called in a row: `/home/me/env/bin/pytest -q` is `pytest -q`, or the place would
// fill the row and its name be what is cut.
std::string name_of(std::string_view check) {
    return std::string{agent::first_line(by_program(check), kNameLength)};
}

// Whether `line` runs `command`: `bin/check src` does run `bin/check`, `bin/check-it` does not.
bool runs(std::string_view line, std::string_view command) {
    constexpr std::string_view kBetween = " \t;&|()";
    for (auto at = command.empty() ? line.npos : line.find(command); at != line.npos;
         at = line.find(command, at + 1)) {
        const auto end = at + command.size();
        if ((at == 0 || kBetween.contains(line[at - 1])) &&
            (end == line.size() || kBetween.contains(line[end]))) {
            return true;
        }
    }
    return false;
}

// The checks in `line`, each with the `cd` it runs behind: elsewhere it is another check.
std::vector<std::string> checks_in(std::string_view line) {
    std::vector<std::string> out;
    std::string where;
    for (const auto& command : commands_of(line)) {
        const auto text = one_line(command.text);
        if (text.starts_with("cd ")) {
            where = text == "cd ." ? "" : text + " && ";
        } else if (tools::is_heavy(command.text, {})) {
            out.push_back(where + text);
        }
    }
    return out;
}

} // namespace

std::string named(const Files& files) {
    constexpr std::size_t kNamed = 3;
    std::string out;
    for (const auto& file : files | std::views::take(kNamed)) {
        out += (out.empty() ? "" : ", ") + file;
    }
    return files.size() <= kNamed ? out : std::format("{} and {} more", out, files.size() - kNamed);
}

namespace {

// Why nobody knows.
std::string doubt(const Standing& standing) {
    return standing.files.empty() ? standing.why : named(standing.files) + " changed meanwhile";
}

} // namespace

std::string standing_text(const Standing& standing) {
    if (standing.still == Still::holds) {
        return {};
    }
    if (standing.still == Still::changed) {
        return ", before the last change: " + named(standing.files);
    }
    return ", not known whether it still holds: " + doubt(standing);
}

Standing standing_of(const CheckFact& check,
                     const CheckList::Ran& ran,
                     std::span<const Told<CheckList::Since>> since) {
    Standing out{.why = ran.looks.empty() ? "lol did not see the files it ran on" : ""};
    Files meanwhile;
    for (std::size_t i = 0; i < ran.looks.size(); ++i) {
        const auto& look = ran.looks[i];
        const auto top = look.after ? look.after->top : std::filesystem::path{};
        out.top = i == 0 || out.top == top ? top : std::filesystem::path{};
        const auto& told = since[i];
        if (!look.why.empty() || !told) {
            out.why = look.why.empty() ? told.error() : look.why;
            continue;
        }
        // Files that changed while it ran: its own doing (a formatter, a snapshot), or that of the
        // commands on its line, unless somebody else was at work there. It ran on what it left
        // when nothing came after it, and on what it found when nothing came before.
        const bool quiet = look.during.empty();
        const bool as_left = quiet || (check.last && !ran.beside);
        const bool as_found = quiet || (check.first && !ran.beside);
        const auto put_back = [&](const std::string& file) {
            return as_found && !told->before.contains(file);
        };
        for (const auto& file : told->after) {
            if (!put_back(file)) {
                out.files.insert(file);
            }
        }
        for (const auto& file : look.during) {
            if (!as_left && !put_back(file) && !told->after.contains(file)) {
                meanwhile.insert(file);
            }
        }
    }
    if (!out.files.empty()) {
        out.still = Still::changed;
    } else if (out.why.empty() && meanwhile.empty()) {
        out.still = Still::holds;
    } else if (out.why.empty()) {
        out.files = std::move(meanwhile);
    }
    return out;
}

namespace {

// The files of each checkout as the check began; empty when one was not seen.
std::vector<TreePrint> found_by(const CheckList::Ran& ran) {
    std::vector<TreePrint> out;
    for (const auto& look : ran.looks) {
        if (!look.before) {
            return {};
        }
        out.push_back(*look.before);
    }
    return out;
}

} // namespace

bool CheckList::overrules(const Entry& newer, const Entry& older) {
    const auto again = [&newer](const std::string& check) {
        return std::ranges::contains(newer.checks, check);
    };
    if (newer.check.command == older.check.command) {
        return true;
    }
    if (newer.check.exit == 0) {
        return !older.checks.empty() && std::ranges::all_of(older.checks, again);
    }
    return older.check.exit == 0 && std::ranges::any_of(older.checks, again);
}

bool CheckList::ran(const CheckFact& check, Ran ran) {
    Entry fresh{.check = check, .ran = std::move(ran), .checks = checks_in(check.command)};
    std::vector<Told<Since>> now; // the files as it left them
    for (const auto& look : fresh.ran.looks) {
        now.emplace_back(Since{.before = look.during});
    }
    fresh.standing = standing_of(check, fresh.ran, now);
    if (check.exit.value_or(0) != 0) {
        const auto red = std::ranges::find_if(entries_, [&check](const Entry& e) {
            return e.check.command == check.command && e.check.exit.value_or(0) != 0;
        });
        fresh.red_on = red == entries_.end() ? found_by(fresh.ran) : red->red_on;
    }
    if (std::ranges::any_of(entries_, [&fresh](const Entry& e) {
            return e.ran.started > fresh.ran.started && overrules(e, fresh);
        })) {
        return false;
    }
    std::erase_if(entries_, [&fresh](const Entry& e) {
        return e.ran.started <= fresh.ran.started && overrules(fresh, e);
    });
    entries_.push_back(std::move(fresh));
    if (entries_.size() > kKept) {
        entries_.erase(entries_.begin());
    }
    return true;
}

void CheckList::other(const CheckFact& run, std::uint64_t started) {
    if (run.exit && (!other_ || other_->started <= started)) {
        other_ = {.run = {.command = name_of(run.command), .exit = *run.exit}, .started = started};
    }
}

void CheckList::stands(const Entry& entry, Standing standing, std::uint64_t as_of) {
    const auto it = std::ranges::find_if(entries_, [&entry](const Entry& e) {
        return e.ran.started == entry.ran.started && e.check.command == entry.check.command;
    });
    if (it != entries_.end()) {
        it->standing = std::move(standing);
        it->ran.as_of = as_of;
    }
}

std::vector<CheckList::Check> CheckList::checks() const {
    std::vector<Check> out;
    out.reserve(entries_.size());
    for (const auto& e : entries_) {
        if (e.check.exit) {
            out.push_back({.command = name_of(e.check.command),
                           .whole = e.check.command,
                           .line = e.ran.line,
                           .exit = *e.check.exit,
                           .suite = e.check.suite,
                           .absent = e.check.absent,
                           .took = e.ran.took,
                           .standing = e.standing,
                           .as_of = e.ran.as_of,
                           .call = e.ran.call});
        }
    }
    return out;
}

std::vector<PastCheck> CheckList::hidden() const {
    const auto told = [](const Entry& e) {
        return PastCheck{
            .command = name_of(e.check.command), .exit = -1, .hidden_by = e.check.hidden_by};
    };
    std::vector<PastCheck> out;
    const Entry* last = nullptr;
    for (const auto& e : entries_) {
        if (e.check.exit) {
            continue;
        }
        last = &e;
        if (e.check.suite && e.standing.still != Still::changed) {
            out.push_back(told(e));
        }
    }
    const bool nothing_else = out.empty() && std::ranges::none_of(entries_, [](const Entry& e) {
                                  return e.check.exit.has_value();
                              });
    if (nothing_else && last != nullptr) {
        out.push_back(told(*last));
    }
    const auto later = [this](const Entry& e) { return e.ran.started > other_->started; };
    if (other_ && other_->run.exit != 0 && !no_program(other_->run.exit) &&
        std::ranges::none_of(entries_, later)) {
        out.push_back(other_->run);
    }
    return out;
}

namespace {

// `pytest -x -q` → `pytest`: the same run told another way. An option that is not known to leave
// alone what runs stays (`go test -run=TestFee ./...`): green for a part is no word on the whole.
std::string what_runs(std::string_view command) {
    static constexpr std::array<std::string_view, 12> kHowItIsTold{"-v",
                                                                   "-vv",
                                                                   "-q",
                                                                   "-qq",
                                                                   "-s",
                                                                   "-x",
                                                                   "--verbose",
                                                                   "--quiet",
                                                                   "--silent",
                                                                   "--no-color",
                                                                   "--tb=short",
                                                                   "-count=1"};
    std::string out;
    for (const auto& word : words_of(by_program(command))) {
        if (std::ranges::find(kHowItIsTold, std::string_view{word}) == kHowItIsTold.end()) {
            out += " " + word;
        }
    }
    return out;
}

constexpr std::size_t kShown = 5; // rows of each kind

void tell_more(std::vector<std::string>& rows, std::size_t more) {
    if (more > 0) {
        rows.push_back(std::format("and {} earlier check{}", more, more == 1 ? "" : "s"));
    }
}

// The last few, which say how it stands, and how many came before them.
void keep_last(std::vector<std::string>& rows) {
    const auto more = rows.size() - std::min(rows.size(), kShown);
    rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(more));
    tell_more(rows, more);
}

// `command` as a row names it: what is cut ends in `…`, after a whole word when one ends near.
// Shorter than any name that was cut to be kept (kNameLength), so that those say so too.
std::string shown(std::string_view command) {
    constexpr std::size_t kLongest = kNameLength - 4;
    if (command.size() <= kLongest) {
        return std::string{command};
    }
    const auto gap = command.rfind(' ', kLongest);
    return gap != command.npos && gap > kLongest / 2
               ? std::string{command.substr(0, gap)} + " …"
               : std::string{agent::first_line(command, kLongest)} + "…";
}

// A check nobody can tell of.
struct Untold {
    enum class Was : std::uint8_t { green, hidden, red }; // the later, the longer it stays

    std::string row{}; // `make lint (exit 2)`
    Was was = Was::green;
    std::string why{};     // behind the row: `, before the last change: src/a.cpp`
    std::string why_all{}; // over several rows: `before the last change (src/a.cpp):`
};

// Why, over the checks it holds for.
std::string standing_over(const Standing& standing) {
    return standing.still == Still::changed
               ? std::format("before the last change ({}):", named(standing.files))
               : std::format("not known whether they still hold, {}:", doubt(standing));
}

// The rows of `checks`, a reason that several share told once, over them.
std::vector<std::string> told_once(std::vector<Untold> checks) {
    std::size_t more = 0;
    for (const auto was : {Untold::Was::green, Untold::Was::hidden}) {
        for (auto it = checks.begin(); checks.size() > kShown && it != checks.end();) {
            const bool goes = it->was == was;
            it = goes ? checks.erase(it) : std::next(it);
            more += goes ? 1U : 0U;
        }
    }
    std::vector<std::vector<Untold>> reasons; // the one with the newest check last
    for (auto& check : checks) {
        const auto same = std::ranges::find_if(reasons, [&check](const auto& those) {
            return !check.why_all.empty() && those.front().why_all == check.why_all;
        });
        if (same == reasons.end()) {
            reasons.push_back({std::move(check)});
        } else {
            same->push_back(std::move(check));
            std::rotate(same, std::next(same), reasons.end());
        }
    }
    std::vector<std::string> out;
    for (auto& those : reasons) {
        if (those.size() == 1) {
            out.push_back(those.front().row + those.front().why);
            continue;
        }
        std::ranges::stable_partition(
            those, [](const Untold& check) { return check.was == Untold::Was::red; });
        auto row = those.front().why_all;
        for (const auto& check : those) {
            row += "\n  " + check.row;
        }
        out.push_back(std::move(row));
    }
    tell_more(out, more);
    return out;
}

} // namespace

PastCheck cut_off(std::string_view command, std::chrono::milliseconds after) {
    return {.command = name_of(command),
            .exit = kCutOff,
            .hidden_by = "stopped after " +
                         ui::show::duration(std::chrono::floor<std::chrono::seconds>(after))};
}

bool was_cut_off(const PastCheck& check) {
    return check.exit == kCutOff;
}

CheckRows rows_of(std::span<const CheckList::Check> checks,
                  std::span<const PastCheck> hidden,
                  std::span<const PastCheck> earlier) {
    using Was = Untold::Was;
    CheckRows out;
    std::vector<Untold> unknown;
    const auto ended = [](const auto& check) {
        return std::format("{} (exit {})", shown(check.command), check.exit);
    };
    const auto stood = [&](const auto& check, const Standing& standing, const Standing& of_all) {
        unknown.push_back({.row = ended(check),
                           .was = check.exit == 0 ? Was::green : Was::red,
                           .why = standing_text(standing),
                           .why_all = standing_over(of_all)});
    };
    std::vector<std::string> green; // whole suites, never by a name cut short: two may share it
    for (const auto& check : checks) {
        if (check.exit == 0 && check.suite && check.standing.still == Still::holds) {
            green.push_back(what_runs(check.whole));
        }
    }
    const auto is_green = [&green](std::string_view command) {
        return std::ranges::find(green, what_runs(command)) != green.end();
    };
    const PastCheck* other = nullptr; // CheckList::other()
    const auto not_told = [&](const PastCheck& check) {
        if (check.hidden_by.empty()) {
            other = &check;
            return;
        }
        if (is_green(check.command)) {
            return;
        }
        if (was_cut_off(check)) {
            unknown.push_back({.row = std::format("{} ({})", shown(check.command), check.hidden_by),
                               .was = Was::red}); // it may have been: as little to be missed
            return;
        }
        const auto by = what_hides(check.hidden_by, check.command);
        unknown.push_back({.row = shown(check.command),
                           .was = Was::hidden,
                           .why = std::format(" (result hidden: {})", by),
                           .why_all = std::format("result hidden by {}:", by)});
    };
    for (const auto& past : earlier) {
        if (past.hidden_by.empty()) {
            stood(past,
                  {.why = "the run was stopped after it"},
                  {.why = "the run was stopped after them"});
        } else {
            not_told(past);
        }
    }
    const CheckList::Check* older = nullptr;
    const CheckList::Check* no_run = nullptr;
    for (const auto& check : checks) {
        const auto still = check.standing.still;
        if (check.absent || no_program(check.exit)) {
            no_run = &check;
        } else if (still == Still::holds) {
            (check.exit == 0 ? out.verified : out.failed)
                .push_back(check.exit == 0 ? shown(check.command) : ended(check));
        } else if (still == Still::unknown ||
                   (check.exit != 0 && check.suite && !is_green(check.whole))) {
            // A gate that was red, and that nobody ran again after the fix, is no small thing.
            stood(check, check.standing, check.standing);
        } else {
            older = &check;
        }
    }
    std::ranges::for_each(hidden, not_told);
    const auto nothing = [&] {
        return out.failed.empty() && out.verified.empty() && unknown.empty();
    };
    // One of older files only when it is all there is: silence would read as "nothing was checked".
    if (older != nullptr && older == &checks.back() && nothing()) {
        stood(*older, older->standing, older->standing);
    }
    if (no_run != nullptr && nothing()) {
        unknown.push_back(
            {.row = std::format("{} did not run (exit {})", shown(no_run->command), no_run->exit)});
    }
    if (other != nullptr) {
        unknown.push_back(
            {.row = ended(*other), .was = Was::red, .why = ", which lol does not know as a check"});
    }
    keep_last(out.failed);
    keep_last(out.verified);
    out.unknown = told_once(std::move(unknown));
    return out;
}

std::vector<std::string> as_pins(const CheckRows& rows) {
    std::vector<std::string> out;
    const auto add = [&out](std::string_view word, const std::vector<std::string>& of) {
        for (const auto& row : of) {
            out.push_back(std::format("{}: {}", word, row));
        }
    };
    add("red", rows.failed);
    add("not known", rows.unknown);
    add("green", rows.verified);
    return out;
}

std::vector<agent::CheckFact> for_judge(std::span<const CheckList::Check> checks) {
    using Tree = agent::CheckFact::Tree;
    std::vector<agent::CheckFact> out;
    for (const auto& check : checks) {
        const auto& line = check.line;
        const auto& standing = check.standing;
        auto fact = std::ranges::find_if(out, [&](const agent::CheckFact& f) {
            return f.command == line && f.call == check.call;
        });
        if (fact == out.end()) {
            fact = out.insert(
                fact,
                {.command = line, .tree = Tree::same, .top = standing.top, .call = check.call});
        } else if (fact->top != standing.top) {
            fact->top.clear();
        }
        if (standing.still == Still::changed) {
            fact->tree = Tree::changed;
            fact->detail = named(standing.files);
        } else if (standing.still == Still::unknown && fact->tree == Tree::same) {
            fact->tree = Tree::unknown;
            fact->detail = doubt(standing);
        }
        if (check.exit != 0 && standing.broken_here) {
            fact->broken.push_back(check.whole);
        }
    }
    return out;
}

std::vector<tools::CheckRecord>
receipts(std::span<const CheckList::Check> checks,
         std::span<const std::string> gates,
         std::string_view home,
         const std::function<std::string(std::string_view)>& scrub) {
    std::vector<tools::CheckRecord> out;
    std::vector<tools::CheckRecord> others;
    for (const auto& check : checks | std::views::reverse) {
        auto shown = check.standing.files; // the name of a file nobody committed stays here
        std::erase_if(shown,
                      [&](const auto& file) { return !check.standing.committed.contains(file); });
        const bool gate = std::ranges::any_of(
            gates, [&](const std::string& g) { return runs(check.command, g); });
        (gate ? out : others)
            .push_back({.command = without_homes(scrub(check.command), home),
                        .exit = check.exit,
                        .took = check.took,
                        .still = check.standing.still,
                        .files = scrub(named(shown))});
    }
    std::ranges::move(others, std::back_inserter(out));
    return out;
}

} // namespace lol::app
