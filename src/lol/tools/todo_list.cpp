#include "lol/tools/todo_list.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <string_view>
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

namespace {

std::string string_at(const boost::json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    return v != nullptr && v->is_string() ? std::string(v->get_string()) : std::string{};
}

std::vector<std::string> strings_at(const boost::json::object& o, std::string_view key) {
    std::vector<std::string> out;
    if (const auto* v = o.if_contains(key); v != nullptr && v->is_array()) {
        for (const auto& s : v->get_array()) {
            if (s.is_string() && !s.get_string().empty()) {
                out.emplace_back(s.get_string());
            }
        }
    }
    return out;
}

TodoStatus status_of(std::string_view s) {
    if (s == "in_progress") {
        return TodoStatus::in_progress;
    }
    if (s == "done") {
        return TodoStatus::done;
    }
    if (s == "dropped") {
        return TodoStatus::dropped;
    }
    return TodoStatus::pending;
}

} // namespace

TodoItem todo_item_of(const boost::json::object& o) {
    return TodoItem{.text = string_at(o, "text"),
                    .status = status_of(string_at(o, "status")),
                    .pr = string_at(o, "pr"),
                    .why = string_at(o, "why"),
                    .needs = strings_at(o, "needs")};
}

std::string_view name_of(TodoStatus status) {
    switch (status) {
    case TodoStatus::in_progress:
        return "in_progress";
    case TodoStatus::done:
        return "done";
    case TodoStatus::dropped:
        return "dropped";
    case TodoStatus::pending:
        break;
    }
    return "pending";
}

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
    // By the words alone only when the item's PR is gone from the call: renamed, or the list
    // was given PRs. Else a new PR's `tests` would take the place of an old PR's.
    const auto named = [&](const std::string& pr) {
        return std::ranges::any_of(next, [&](const TodoItem& i) { return i.pr == pr; });
    };
    pair_up([&](auto o, auto n) { return old[o].text == next[n].text && !named(old[o].pr); });
    // Only what is open is reworded on the way: a done item keeps its words.
    pair_up([&](auto o, auto n) {
        return open(old[o]) && old[o].pr == next[n].pr && old_place[o] == next_place[n];
    });

    out.items = std::move(next);
    if (cleared && std::ranges::none_of(old, open)) {
        return out;
    }
    // Each missing one goes back behind the one it followed.
    std::ptrdiff_t at = 0;
    std::ptrdiff_t added = 0;
    for (std::size_t o = 0; o < old.size(); ++o) {
        if (const auto& paired = now[o]) {
            at = std::max(at, static_cast<std::ptrdiff_t>(*paired) + added + 1);
            continue;
        }
        auto missing = old[o];
        if (open(missing)) {
            out.left_out.push_back(missing.text);
            missing.status = TodoStatus::dropped;
            missing.left_out = true;
        } else if (cleared) {
            continue;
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

namespace {

// Settled: done, or dropped by choice; one only left out still holds what needs it. Unknown:
// no PR and no item by that name.
std::optional<bool> settled(const std::vector<TodoItem>& items, const std::string& name) {
    bool found = false;
    for (const auto& i : items) {
        if (i.pr == name || i.text == name) {
            found = true;
            if (open(i) || i.left_out) {
                return false;
            }
        }
    }
    return found ? std::optional{true} : std::nullopt;
}

void add_once(std::vector<std::string>& out, const std::string& name) {
    if (!std::ranges::contains(out, name)) {
        out.push_back(name);
    }
}

std::string_view box(TodoStatus status) {
    switch (status) {
    case TodoStatus::in_progress:
        return "[~]";
    case TodoStatus::done:
        return "[x]";
    case TodoStatus::dropped:
        return "[-]";
    case TodoStatus::pending:
        break;
    }
    return "[ ]";
}

std::string line_of(const TodoItem& item, std::string_view indent) {
    auto out = std::format("{}{} {}", indent, box(item.status), item.text);
    if (item.status == TodoStatus::dropped) {
        out += std::format(" (dropped: {})", item.why.empty() ? "no reason given" : item.why);
    }
    return out;
}

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const auto& n : names) {
        out += (out.empty() ? "" : ", ") + n;
    }
    return out;
}

} // namespace

std::vector<std::string> waits_for(const std::vector<TodoItem>& items, const TodoItem& item) {
    std::vector<std::string> out;
    for (const auto& need : item.needs) {
        const auto known = settled(items, need);
        if (need != item.text && need != item.pr && known && !*known) {
            add_once(out, need);
        }
    }
    return out;
}

namespace {

// An item of the PR itself: the PR's own order, nothing the PR waits for.
bool inside(const std::vector<TodoItem>& items, const std::string& pr, const std::string& need) {
    return need == pr || std::ranges::any_of(items, [&](const TodoItem& o) {
               return o.pr == pr && o.text == need;
           });
}

} // namespace

std::vector<std::string> waits_for_pr(const std::vector<TodoItem>& items, const std::string& pr) {
    std::vector<std::string> out;
    for (const auto& i : items) {
        if (i.pr != pr || !open(i)) {
            continue;
        }
        for (const auto& need : waits_for(items, i)) {
            if (!inside(items, pr, need)) {
                add_once(out, need);
            }
        }
    }
    return out;
}

std::vector<std::string> waits_on_item(const std::vector<TodoItem>& items, const TodoItem& item) {
    auto out = open(item) ? waits_for(items, item) : std::vector<std::string>{};
    if (!item.pr.empty()) {
        std::erase_if(out, [&](const std::string& need) { return !inside(items, item.pr, need); });
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> unknown_needs(const std::vector<TodoItem>& items) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& i : items) {
        for (const auto& need : i.needs) {
            if (!settled(items, need)) {
                out.emplace_back(i.text, need);
            }
        }
    }
    return out;
}

std::string render_todo(const std::vector<TodoItem>& items) {
    std::string out;
    const auto groups = by_pr(items);
    const bool flat = groups.size() == 1 && groups.front().pr.empty();
    for (const auto& g : groups) {
        if (!g.pr.empty() && g.finished()) {
            // A finished PR is one line: a long program's list stays small, and its items are
            // settled (left out of the next call, they go without a word).
            const auto dropped =
                std::ranges::count(g.items, TodoStatus::dropped, &TodoItem::status);
            out += std::format("PR {}: done ({} item{}{})\n",
                               g.pr,
                               g.items.size(),
                               g.items.size() == 1 ? "" : "s",
                               dropped == 0 ? std::string{} : std::format(", {} dropped", dropped));
            continue;
        }
        if (!flat) {
            const auto done = std::ranges::count(g.items, TodoStatus::done, &TodoItem::status);
            const auto counted = std::ranges::count_if(
                g.items, [](const TodoItem& i) { return i.status != TodoStatus::dropped; });
            const auto waits = waits_for_pr(items, g.pr);
            out += std::format("{}: {}/{} done{}\n",
                               g.pr.empty() ? std::string{"No PR"} : "PR " + g.pr,
                               done,
                               counted,
                               waits.empty() ? "" : ", needs " + joined(waits));
        }
        for (const auto& i : g.items) {
            out += line_of(i, flat ? "" : "  ");
            if (const auto waits = waits_on_item(items, i); !waits.empty()) {
                out += " (needs " + joined(waits) + ")";
            }
            out += '\n';
        }
    }
    return out;
}

} // namespace lol::tools
