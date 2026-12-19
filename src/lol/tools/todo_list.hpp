#pragma once

#include "lol/tools/state.hpp"

#include <boost/json/object.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What the `todo` tool does to the list (contracts § 3). The model sends the whole list on every
// call, and weaker ones forget items: nothing that was on it disappears without a word.
namespace lol::tools {

// One item of a `todo` call's `items`, as the schema has it. Fields that are missing or of the
// wrong type are empty.
[[nodiscard]] TodoItem todo_item_of(const boost::json::object& o);
// `pending` · `in_progress` · `done` · `dropped`.
[[nodiscard]] std::string_view name_of(TodoStatus status);

struct TodoUpdate {
    std::vector<TodoItem> items; // the list as it now is
    // Open items the call did not name: now dropped, for no reason.
    std::vector<std::string> left_out;
};

// `next` takes the place of `old`. An item is the one it was when its text is, or when it
// stands where that one stood in its PR: then it was reworded. An empty `next` clears the list,
// apart from what was open.
[[nodiscard]] TodoUpdate update_todo(const std::vector<TodoItem>& old, std::vector<TodoItem> next);

struct TodoGroup {
    std::string pr; // empty: the items that belong to no PR
    std::vector<TodoItem> items;

    // Nothing in it is open, and something is done.
    [[nodiscard]] bool finished() const;
};

// The list by PR, in the order the PRs first appear.
[[nodiscard]] std::vector<TodoGroup> by_pr(const std::vector<TodoItem>& items);

// What `item` needs that is not settled yet, in its order: an item that is open, or a PR with
// an open item. What names nothing on the list does not hold it (unknown_needs() says so).
[[nodiscard]] std::vector<std::string> waits_for(const std::vector<TodoItem>& items,
                                                 const TodoItem& item);
// The same for a PR: what any of its items waits for, outside the PR itself.
[[nodiscard]] std::vector<std::string> waits_for_pr(const std::vector<TodoItem>& items,
                                                    const std::string& pr);
// What an open item's own line says it waits for: all of it without a PR; in a PR, only what is
// inside that PR (the PR's line says the rest).
[[nodiscard]] std::vector<std::string> waits_on_item(const std::vector<TodoItem>& items,
                                                     const TodoItem& item);
// Each need, by its item's text, that names no PR and no item on the list.
[[nodiscard]] std::vector<std::pair<std::string, std::string>>
unknown_needs(const std::vector<TodoItem>& items);

// The list as the model reads it, after every call and after a compaction, one line an item
// and its text whole (the model sends it back as it reads it here): by PR when it has any
// (`PR <title>: 1/2 done, needs <what>`), each item `[ ]` `[~]` `[x]` or `[-]`. A finished PR is
// one line, `PR <title>: done (3 items)`.
[[nodiscard]] std::string render_todo(const std::vector<TodoItem>& items);

} // namespace lol::tools
