#include "lol/tools/todo_list.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <optional>
#include <utility>

namespace lol::tools {

namespace {

bool open(const TodoItem& item) {
    return item.status == TodoStatus::pending || item.status == TodoStatus::in_progress;
}

// Where each item stands among those of its PR.
std::vector<std::size_t> places(const std::vector<TodoItem>& items) {
    std::vector<std::size_t> out;
    out.reserve(items.size());
    for (auto it = items.begin(); it != items.end(); ++it) {
        out.push_back(static_cast<std::size_t>(std::count_if(
            items.begin(), it, [&](const TodoItem& before) { return before.pr == it->pr; })));
    }
    return out;
}

} // namespace

TodoUpdate update_todo(const std::vector<TodoItem>& old, std::vector<TodoItem> next) {
    TodoUpdate out;
    const bool cleared = next.empty();
    const auto old_place = places(old);
    const auto next_place = places(next);
    std::vector<std::optional<std::size_t>> now(old.size()); // which of `next` each old one is
    std::vector<bool> taken(next.size());
    const auto pair_up = [&](const std::function<bool(std::size_t, std::size_t)>& same) {
        for (std::size_t o = 0; o < old.size(); ++o) {
            for (std::size_t n = 0; n < next.size() && !now[o]; ++n) {
                if (!taken[n] && same(o, n)) {
                    now[o] = n;
                    taken[n] = true;
                }
            }
        }
    };
    // The surest way first. Two PRs may each have an item with the same text.
    pair_up([&](auto o, auto n) { return old[o].text == next[n].text && old[o].pr == next[n].pr; });
    pair_up([&](auto o, auto n) { return old[o].text == next[n].text; });
    pair_up([&](auto o, auto n) {
        return old[o].pr == next[n].pr && old_place[o] == next_place[n] && !old[o].left_out;
    });

    out.items = std::move(next);
    if (cleared && std::ranges::none_of(old, open)) {
        return out;
    }
    // Each missing one goes back behind the one it followed.
    std::ptrdiff_t at = 0;
    std::ptrdiff_t added = 0;
    for (std::size_t o = 0; o < old.size(); ++o) {
        if (now[o]) {
            at = std::max(at, static_cast<std::ptrdiff_t>(*now[o]) + added + 1);
            continue;
        }
        auto missing = old[o];
        if (open(missing)) {
            out.left_out.push_back(missing.text);
            missing.status = TodoStatus::dropped;
            missing.left_out = true;
        } else if (cleared) {
            continue;
        } else if (missing.status == TodoStatus::done) {
            out.kept.push_back(missing.text);
        }
        out.items.insert(out.items.begin() + at, std::move(missing));
        ++at;
        ++added;
    }
    return out;
}

bool TodoGroup::finished() const {
    return std::ranges::none_of(items, open) &&
           std::ranges::contains(items, TodoStatus::done, &TodoItem::status);
}

std::vector<TodoGroup> by_pr(const std::vector<TodoItem>& items) {
    std::vector<TodoGroup> out;
    for (const auto& item : items) {
        auto it = std::ranges::find(out, item.pr, &TodoGroup::pr);
        if (it == out.end()) {
            it = out.insert(out.end(), TodoGroup{.pr = item.pr, .items = {}});
        }
        it->items.push_back(item);
    }
    return out;
}

} // namespace lol::tools
