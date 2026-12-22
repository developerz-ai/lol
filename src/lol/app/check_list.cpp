#include "lol/app/check_list.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/bug_report.hpp"
#include "lol/app/command_line.hpp"
#include "lol/tools/heavy.hpp"

#include <algorithm>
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

bool CheckList::overrules(const Entry& newer, const Entry& older) {
    const auto again = [&newer](const std::string& check) {
        return std::ranges::contains(newer.checks, check);
    };
    if (newer.command == older.command) {
        return true;
    }
    if (newer.exit == 0) {
        return !older.checks.empty() && std::ranges::all_of(older.checks, again);
    }
    return older.exit == 0 && std::ranges::any_of(older.checks, again);
}

bool CheckList::ran(const CheckFact& check,
                    std::string tree,
                    Start start,
                    std::chrono::milliseconds took) {
    Entry fresh{.command = check.command,
                .tree = std::move(tree),
                .exit = check.exit,
                .checks = checks_in(check.command),
                .start = start,
                .took = took};
    if (std::ranges::any_of(entries_, [&fresh](const Entry& e) {
            return e.start > fresh.start && overrules(e, fresh);
        })) {
        return false;
    }
    std::erase_if(entries_, [&fresh](const Entry& e) {
        return e.start <= fresh.start && overrules(fresh, e);
    });
    entries_.push_back(std::move(fresh));
    if (entries_.size() > kKept) {
        entries_.erase(entries_.begin());
    }
    return true;
}

std::vector<CheckList::Check> CheckList::checks() const {
    std::vector<Check> out;
    out.reserve(entries_.size());
    for (const auto& e : entries_) {
        if (e.exit) {
            out.push_back({.command = std::string{agent::first_line(e.command, kNameLength)},
                           .exit = *e.exit,
                           .took = e.took,
                           .stale = changed_since(e.tree, e.start.changes)});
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
        const bool gate = std::ranges::any_of(
            gates, [&](const std::string& g) { return runs(check.command, g); });
        (gate ? out : others)
            .push_back({.command = without_homes(scrub(check.command), home),
                        .exit = check.exit,
                        .took = check.took,
                        .stale = check.stale});
    }
    std::ranges::move(others, std::back_inserter(out));
    return out;
}

} // namespace lol::app
