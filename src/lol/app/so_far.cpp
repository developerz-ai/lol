#include "lol/app/so_far.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <utility>

namespace lol::app {

void add_checks(std::vector<PastCheck>& checks, std::vector<PastCheck> newer) {
    constexpr std::size_t kKept = 20;
    for (auto& check : newer) {
        std::erase_if(checks, [&](const PastCheck& c) { return c.command == check.command; });
        checks.push_back(std::move(check));
    }
    if (checks.size() > kKept) {
        checks.erase(checks.begin(), checks.end() - static_cast<std::ptrdiff_t>(kKept));
    }
}

void add_files(std::vector<FileChange>& files, const std::vector<FileChange>& more) {
    for (const auto& change : more) {
        const auto it = std::ranges::find(files, change.path, &FileChange::path);
        if (it == files.end()) {
            files.push_back(change);
            continue;
        }
        it->added += change.added;
        it->removed += change.removed;
    }
}

void add(SoFar& run, SoFar more) {
    add_files(run.files, more.files);
    add_checks(run.checks, std::move(more.checks));
    for (auto& pr : more.other_prs) {
        std::erase_if(run.other_prs, [&pr](const OtherPr& known) {
            return known.repo == pr.repo && known.number == pr.number;
        });
        run.other_prs.push_back(std::move(pr));
    }
    std::ranges::copy_if(more.unknown, std::back_inserter(run.unknown), [&run](const auto& row) {
        return !std::ranges::contains(run.unknown, row);
    });
    if (!run.data) { // else its own is the older one
        run.data = std::move(more.data);
        run.copies = std::move(more.copies);
    }
    run.worked += more.worked;
    run.estimated = run.estimated || more.estimated;
}

} // namespace lol::app
