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
    auto path = dir / std::format("{}.txt", id);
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

// Past the cap the whole result goes to a file; the model gets the pointer.
void bound(ToolResult& r, Ctx& ctx, std::size_t cap) {
    const auto id = ctx.call_id.empty() ? std::string("call") : ctx.call_id;
    auto saved = spill_text(ctx.scratch_dir / "out", id, r.content);
    if (!saved) {
        r.content = std::format("{}\n[output cut at {} bytes; saving the rest failed: {}]",
                                std::string_view(r.content).substr(0, cap),
                                cap,
                                saved.error());
        return;
    }
    r.content = std::format("output saved: {} ({} lines) — page it with read/grep",
                            saved->string(),
                            count_lines(r.content));
}

} // namespace

boost::asio::awaitable<ToolResult>
LocalExecutor::call(std::string_view name, const boost::json::value& args, Ctx& ctx) {
    auto repaired = repair(registry_, name, args);
    if (!repaired) {
        auto r = fail(repaired.error());
        r.content += ctx.agent.reminders->drain_block();
        co_return r;
    }
    ToolResult r;
    try {
        r = co_await repaired->tool->run(repaired->args, ctx);
    } catch (const boost::system::system_error& e) {
        r = fail(e.code() == boost::asio::error::operation_aborted
                     ? std::string("cancelled")
                     : std::format("{} failed: {}", repaired->tool->name, e.what()));
    } catch (const std::exception& e) {
        r = fail(std::format("{} failed: {}", repaired->tool->name, e.what()));
    }
    if (r.content.size() > kResultCapBytes) {
        bound(r, ctx, kResultCapBytes);
    }
    if (ctx.step != nullptr && !ctx.step->take(r.content.size())) {
        bound(r, ctx, kResultCapBytes);
    }
    r.content += ctx.agent.reminders->drain_block();
    co_return r;
}

} // namespace lol::tools
