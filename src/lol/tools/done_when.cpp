// done_when (contracts § 4): the checkable items the judge holds the run to. /feature and -p only;
// called once at the start, may be called again to refine (each call replaces the list).

#include "lol/tools/builtin.hpp"
#include "lol/tools/state.hpp"

#include <format>
#include <string_view>

namespace lol::tools {

namespace {

boost::asio::awaitable<ToolResult> run_done_when(const Args& args, Ctx& ctx) {
    std::vector<std::string> items;
    for (const auto& v : args.at("items").as_array()) {
        const std::string_view text = v.as_string();
        if (text.find_first_not_of(" \t\n") == std::string_view::npos) {
            co_return fail("done_when: an item is empty; each item is one checkable outcome");
        }
        items.emplace_back(text);
    }
    ctx.agent.done_when = std::move(items);
    co_return ok(std::format("recorded {} items", ctx.agent.done_when.size()));
}

} // namespace

Tool done_when_tool() {
    return Tool{
        .name = "done_when",
        .description =
            "First call on a goal with a finish line (\"done when …\", \"make X work\"): record "
            "what done means as checkable outcomes (a command that passes, a PR "
            "merged, a behaviour visible). Call it once at the start; call again to refine — the "
            "list is replaced. The judge checks the run against these items.",
        .schema = schema(R"({
            "type": "object",
            "properties": {
                "items": {
                    "type": "array",
                    "description": "one checkable outcome per item",
                    "items": {"type": "string"},
                    "minItems": 1
                }
            },
            "required": ["items"]
        })"),
        .run = run_done_when,
    };
}

} // namespace lol::tools
