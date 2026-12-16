#pragma once

#include "lol/tools/state.hpp"

#include <string>
#include <vector>

// What the `todo` tool does to the list (contracts § 3). The model sends the whole list on every
// call, and weaker ones forget items: nothing that was on it disappears without a word.
namespace lol::tools {

struct TodoUpdate {
    std::vector<TodoItem> items; // the list as it now is
    std::vector<std::string>
        left_out;                  // open items the call did not name: now dropped, for no reason
    std::vector<std::string> kept; // done items it did not name: still done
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

} // namespace lol::tools
