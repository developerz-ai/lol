#include "lol/tools/executor.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/state.hpp"

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <exception>
#include <format>
#include <system_error>

namespace lol::tools {

bool StepBudget::take(std::size_t n) noexcept {
    auto left = left_.load();
    while (n <= left) {
        if (left_.compare_exchange_weak(left, left - n)) {
            return true;
        }
    }
    return false;
}

std::expected<std::filesystem::path, std::string>
spill_text(const std::filesystem::path& dir, std::string_view id, std::string_view text) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", dir.string(), ec.message()));
    }
    auto path = dir / std::format("{}.txt", safe_stem(id));
    if (auto w = write_atomic(path, text); !w) {
        return std::unexpected(w.error());
    }
    return path;
}

namespace {

std::size_t count_lines(std::string_view s) {
    return static_cast<std::size_t>(std::ranges::count(s, '\n')) +
           (s.empty() || s.back() == '\n' ? 0 : 1);
}

// Past the cap the whole result goes to a file; the model gets the pointer. When saving fails,
// the head of the result is kept, cut so that it and the note together fit in `cap`.
void bound(ToolResult& r, Ctx& ctx, std::size_t cap) {
    const auto id = ctx.call_id.empty() ? std::string("call") : ctx.call_id;
    auto saved = spill_text(ctx.scratch_dir / "out", id, r.content);
    if (!saved) {
        const auto note = std::format("\n[output cut; saving it failed: {}]", saved.error());
        const auto keep = cap > note.size() ? cap - note.size() : 0;
        r.content = std::format("{}{}", std::string_view(r.content).substr(0, keep), note);
        return;
    }
    r.content = std::format("output saved: {} ({} lines) — page it with read/grep",
                            saved->string(),
                            count_lines(r.content));
}

} // namespace

boost::asio::awaitable<ToolResult>
LocalExecutor::call(std::string_view name, const boost::json::value& args, Ctx& ctx) {
    // Owned copies: the registry may change (an MCP server coming or going) while this call is
    // suspended, so nothing below may point into it.
    std::string tool_name(name);
    RunFn run;
    Args run_args;
    ToolResult r;
    try {
        auto repaired = repair(registry_, name, args);
        if (!repaired) {
            r = fail(repaired.error());
        } else {
            tool_name = repaired->tool->name;
            run = repaired->tool->run;
            run_args = std::move(repaired->args);
            if (!run) {
                r = fail(std::format("{} has no implementation", tool_name));
            }
        }
    } catch (const std::exception& e) {
        r = fail(std::format("{}: arguments could not be checked: {}", tool_name, e.what()));
    }
    if (!run) {
        r.content += ctx.agent.reminders->drain_block();
        co_return r;
    }
    try {
        r = co_await run(run_args, ctx);
    } catch (const boost::system::system_error& e) {
        r = fail(e.code() == boost::asio::error::operation_aborted
                     ? std::string("cancelled")
                     : std::format("{} failed: {}", tool_name, e.what()));
    } catch (const std::exception& e) {
        r = fail(std::format("{} failed: {}", tool_name, e.what()));
    }
    // Spilled once at most: a pointer is never spilled over the output it points to.
    bool spilled = false;
    if (r.content.size() > kResultCapBytes) {
        bound(r, ctx, kResultCapBytes);
        spilled = true;
    }
    if (ctx.step != nullptr && !ctx.step->take(r.content.size()) && !spilled) {
        bound(r, ctx, ctx.step->left());
    }
    r.content += ctx.agent.reminders->drain_block();
    co_return r;
}

} // namespace lol::tools
