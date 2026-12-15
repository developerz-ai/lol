// todo (contracts § 3): the run's visible checklist, a full-list replace on every call. Lives in
// the agent's state (and the session row), never a file in the repo.

#include "lol/tools/builtin.hpp"
#include "lol/tools/state.hpp"

#include <algorithm>
#include <format>
#include <string_view>

namespace lol::tools {

namespace {

TodoStatus parse_status(std::string_view s) {
    if (s == "in_progress") {
        return TodoStatus::in_progress;
    }
    if (s == "done") {
        return TodoStatus::done;
    }
    return TodoStatus::pending; // the schema's enum already refused anything else
}

std::string_view mark(TodoStatus s) {
    switch (s) {
    case TodoStatus::pending:
        return "[ ]";
    case TodoStatus::in_progress:
        return "[~]";
    case TodoStatus::done:
        return "[x]";
    }
    return "[ ]";
}

boost::asio::awaitable<ToolResult> run_todo(const Args& args, Ctx& ctx) {
    std::vector<TodoItem> items;
    for (const auto& v : args.at("items").as_array()) {
        const auto& o = v.as_object();
        const std::string_view text = o.at("text").as_string();
        if (text.find_first_not_of(" \t\n") == std::string_view::npos) {
            co_return fail("todo: an item's text is empty");
        }
        items.push_back(TodoItem{.text = std::string(text),
                                 .status = parse_status(o.at("status").as_string())});
    }
    ctx.agent.todo = std::move(items);
    if (ctx.agent.todo.empty()) {
        co_return ok("todo list cleared");
    }
    std::string out;
    for (const auto& i : ctx.agent.todo) {
        out += std::format("{} {}\n", mark(i.status), i.text);
    }
    const auto active =
        std::ranges::count(ctx.agent.todo, TodoStatus::in_progress, &TodoItem::status);
    if (active > 1) {
        out += std::format("note: {} items are in_progress; keep one at a time\n", active);
    }
    out.pop_back();
    co_return ok(std::move(out));
}

} // namespace

Tool todo_tool() {
    return Tool{
        .name = "todo",
        .description =
            "The run's visible checklist. Use it when a task has 3 or more distinct steps, "
            "before starting them. Send the full list on every call: it replaces the previous one. "
            "Mark an item in_progress when "
            "you start it (one at a time) and done as soon as it is actually done.",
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
                            "status": {"type": "string", "enum": ["pending", "in_progress", "done"]}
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
