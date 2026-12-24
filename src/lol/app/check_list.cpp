#include "lol/app/check_list.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/bug_report.hpp"
#include "lol/app/command_line.hpp"
#include "lol/tools/heavy.hpp"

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
            out.push_back({.command = std::string{agent::first_line(e.check.command, kNameLength)},
                           .whole = e.check.command,
                           .line = e.ran.line,
                           .exit = *e.check.exit,
                           .suite = e.check.suite,
                           .took = e.ran.took,
                           .standing = e.standing,
                           .as_of = e.ran.as_of});
        }
    }
    return out;
}

std::vector<PastCheck> CheckList::hidden() const {
    const auto told = [](const Entry& e) {
        return PastCheck{.command = std::string{agent::first_line(e.check.command, kNameLength)},
                         .exit = -1,
                         .hidden_by = e.check.hidden_by};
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
    for (const auto& word : words_of(command)) {
        if (std::ranges::find(kHowItIsTold, std::string_view{word}) == kHowItIsTold.end()) {
            out += " " + word;
        }
    }
    return out;
}

// The last few, which say how it stands, and how many came before them.
void keep_last(std::vector<std::string>& rows) {
    constexpr std::size_t kShown = 5;
    if (rows.size() <= kShown) {
        return;
    }
    const auto more = rows.size() - kShown;
    rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(more));
    rows.insert(rows.begin(), std::format("{} earlier check{}", more, more == 1 ? "" : "s"));
}

} // namespace

CheckRows rows_of(std::span<const CheckList::Check> checks,
                  std::span<const PastCheck> hidden,
                  std::span<const PastCheck> earlier) {
    CheckRows out;
    const auto ended = [](const auto& check) {
        return std::format("{} (exit {})", check.command, check.exit);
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
    const auto not_told = [&](const PastCheck& check) {
        if (!is_green(check.command)) {
            out.unknown.push_back(
                std::format("{} (result hidden: {})", check.command, check.hidden_by));
        }
    };
    for (const auto& past : earlier) {
        if (past.hidden_by.empty()) {
            out.unknown.push_back(ended(past) +
                                  standing_text({.why = "the run was stopped after it"}));
        } else {
            not_told(past);
        }
    }
    const CheckList::Check* older = nullptr;
    const CheckList::Check* no_run = nullptr;
    for (const auto& check : checks) {
        const auto still = check.standing.still;
        if (check.exit == 126 || check.exit == 127) { // the shell found no such program: `python`
            no_run = &check;
        } else if (still == Still::holds) {
            (check.exit == 0 ? out.verified : out.failed)
                .push_back(check.exit == 0 ? check.command : ended(check));
        } else if (still == Still::unknown ||
                   (check.exit != 0 && check.suite && !is_green(check.whole))) {
            // A gate that was red, and that nobody ran again after the fix, is no small thing.
            out.unknown.push_back(ended(check) + standing_text(check.standing));
        } else {
            older = &check;
        }
    }
    std::ranges::for_each(hidden, not_told);
    // One of older files only when it is all there is: silence would read as "nothing was checked".
    if (older != nullptr && older == &checks.back() && out.failed.empty() && out.verified.empty() &&
        out.unknown.empty()) {
        out.unknown.push_back(ended(*older) + standing_text(older->standing));
    }
    if (no_run != nullptr && out.failed.empty() && out.verified.empty() && out.unknown.empty()) {
        out.unknown.push_back(
            std::format("{} did not run (exit {})", no_run->command, no_run->exit));
    }
    keep_last(out.failed);
    keep_last(out.verified);
    keep_last(out.unknown);
    return out;
}

std::vector<agent::CheckFact> for_judge(std::span<const CheckList::Check> checks) {
    using Tree = agent::CheckFact::Tree;
    std::vector<agent::CheckFact> out;
    for (const auto& check : checks) {
        const auto& line = check.line;
        const auto& standing = check.standing;
        auto fact = std::ranges::find(out, line, &agent::CheckFact::command);
        if (fact == out.end()) {
            fact = out.insert(fact, {.command = line, .tree = Tree::same});
        }
        if (standing.still == Still::changed) {
            *fact = {.command = line, .tree = Tree::changed, .detail = named(standing.files)};
        } else if (standing.still == Still::unknown && fact->tree == Tree::same) {
            fact->tree = Tree::unknown;
            fact->detail = doubt(standing);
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
