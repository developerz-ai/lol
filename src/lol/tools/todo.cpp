// todo (contracts § 3): the run's visible checklist. The model sends the whole list on every call;
// nothing on it goes without a word (todo_list.hpp). Lives in the agent's state (and the session
// row), never a file in the repo.

#include "lol/tools/builtin.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/todo_list.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools {

namespace {

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const auto& n : names) {
        out += (out.empty() ? "" : ", ") + n;
    }
    return out;
}

// What the model should know and may have missed: said, never refused.
std::string notes(const TodoUpdate& update) {
    std::string out;
    if (!update.left_out.empty()) {
        out += std::format("note: left out, so dropped: {}. Name it again to keep it, or drop it "
                           "with a why\n",
                           joined(update.left_out));
    }
    const auto& items = update.items;
    for (const auto& i : items) {
        if (i.status != TodoStatus::in_progress) {
            continue;
        }
        if (const auto waits = waits_for(items, i); !waits.empty()) {
            out +=
                std::format("note: {} is in progress, but {} is not done\n", i.text, joined(waits));
        }
    }
    for (const auto& [text, need] : unknown_needs(items)) {
        out += std::format("note: {} needs {}, which is no PR or item on the list\n", text, need);
    }
    const auto active = std::ranges::count(items, TodoStatus::in_progress, &TodoItem::status);
    if (active > 1) {
        out += std::format("note: {} items are in_progress; keep one at a time\n", active);
    }
    return out;
}

boost::asio::awaitable<ToolResult> run_todo(const Args& args, Ctx& ctx) {
    std::vector<TodoItem> items;
    for (const auto& v : args.at("items").as_array()) {
        const auto& o = v.as_object();
        const std::string_view text = o.at("text").as_string();
        if (text.find_first_not_of(" \t\n") == std::string_view::npos) {
            co_return fail("todo: an item's text is empty");
        }
        items.push_back(todo_item_of(o));
    }
    auto update = update_todo(ctx.agent.todo, std::move(items));
    const auto said = notes(update);
    ctx.agent.todo = std::move(update.items);
    if (ctx.agent.todo.empty()) {
        co_return ok("todo list cleared");
    }
    auto out = render_todo(ctx.agent.todo);
    out += said;
    out.pop_back();
    co_return ok(std::move(out));
}

} // namespace

Tool todo_tool() {
    return Tool{
        .name = "todo",
        .description =
            "The run's visible checklist. Use it when a task has 3 or more distinct steps, "
            "before starting them. Send the whole list on every call, in order. Mark an item "
            "in_progress when you start it (one at a time) and done with your next call, the last "
            "with the check that proves it: never a reply of its own. Work for several PRs: give "
            "each item its PR, dependencies first and named in needs; a PR is a whole capability "
            "with its tests. Drop an item with a why; never just leave it out. An empty list "
            "clears what is done or dropped.",
        .schema = schema(R"({
            "type": "object",
            "properties": {
                "items": {
                    "type": "array",
                    "description": "the whole list, in order",
                    "items": {
                        "type": "object",
                        "properties": {
                            "text": {"type": "string"},
                            "status": {"type": "string", "enum": ["pending", "in_progress", "done", "dropped"]},
                            "pr": {"type": "string", "description": "title of its PR"},
                            "why": {"type": "string", "description": "why it was dropped"},
                            "needs": {"type": "array", "items": {"type": "string"}, "description": "PR titles or item texts done first"}
                        },
                        "required": ["text", "status"]
                    }
                }
            },
            "required": ["items"]
        })"),
        .run = run_todo,
    };
}

} // namespace lol::tools
