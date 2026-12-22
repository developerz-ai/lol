#include "lol/app/check_list.hpp"

#include "lol/app/bug_report.hpp"

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

namespace lol::app {

namespace {

constexpr std::size_t kKept = 50; // commands: a run of days stays bounded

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

} // namespace

bool CheckList::ran(const CheckFact& check, std::uint64_t started, std::chrono::milliseconds took) {
    const auto known = std::ranges::find(entries_, check.command, &Entry::command);
    if (known != entries_.end()) {
        if (known->started > started) {
            return false;
        }
        entries_.erase(known);
    }
    if (check.exit) {
        entries_.push_back(
            {.command = check.command, .exit = *check.exit, .started = started, .took = took});
    }
    if (entries_.size() > kKept) {
        entries_.erase(entries_.begin());
    }
    return true;
}

std::vector<CheckList::Check> CheckList::checks() const {
    std::vector<Check> out;
    out.reserve(entries_.size());
    for (const auto& e : entries_) {
        out.push_back(
            {.command = e.command, .exit = e.exit, .took = e.took, .stale = e.started < changes_});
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
