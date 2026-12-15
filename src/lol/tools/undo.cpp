// undo (contracts § 3, § 12): restores files to before the last steps from the private snapshot
// store. The repo's own .git is never touched.

#include "lol/tools/undo.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"

#include <format>
#include <limits>

namespace lol::tools {

namespace {

boost::asio::awaitable<ToolResult> run_undo(const Args& args, Ctx& ctx) {
    const std::int64_t steps = args.contains("steps") ? args.at("steps").as_int64() : 1;
    if (steps < 1 || steps > std::numeric_limits<int>::max()) {
        co_return fail(
            std::format("undo: steps must be between 1 and {}", std::numeric_limits<int>::max()));
    }
    auto* snapshots = ctx.services.snapshots;
    if (snapshots == nullptr) {
        co_return fail(
            "undo is not available: no snapshot store for this directory (not a git repo?)");
    }
    auto restored = co_await snapshots->restore(static_cast<int>(steps));
    if (!restored) {
        co_return fail(std::format("undo failed: {}", restored.error()));
    }
    if (restored->empty()) {
        co_return ok("restored 0 files: those steps changed nothing on disk");
    }
    std::string out = std::format("restored {} files:", restored->size());
    for (const auto& p : *restored) {
        out += std::format("\n- {}", p.string());
        ctx.agent.files.forget(p); // changed under the agent: it must read again before editing
    }
    co_return ok(std::move(out));
}

} // namespace

Tool undo_tool() {
    return Tool{
        .name = "undo",
        .description =
            "Undo your own last edit(s), instead of git checkout in bash: restore files to how "
            "they were before the last step(s) that edited them, from lol's "
            "private snapshots (the repo's git is untouched). Re-read restored files before "
            "editing.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "steps": {"type": "integer", "description": "how many edit steps to undo (default 1)"}
            }
        })json"),
        .run = run_undo,
    };
}

} // namespace lol::tools
