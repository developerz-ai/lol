#include "lol/app/so_far.hpp"

#include <algorithm>
#include <cstddef>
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

} // namespace lol::app
