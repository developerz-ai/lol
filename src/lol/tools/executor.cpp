#include "lol/tools/executor.hpp"

#include "lol/config/scrub.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"

#include <boost/asio/error.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/string.hpp>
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

std::size_t StepBudget::take_up_to(std::size_t n) noexcept {
    auto left = left_.load();
    while (!left_.compare_exchange_weak(left, left - std::min(n, left))) {
    }
    return std::min(n, left);
}

std::expected<std::filesystem::path, std::string>
spill_text(const std::filesystem::path& dir, std::string_view id, std::string_view text) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", dir.string(), ec.message()));
    }
    auto path = dir / std::format("{}.txt", safe_stem(id));
    if (auto w = write_private(path, text); !w) {
        return std::unexpected(w.error());
    }
    return path;
}

std::string page_call(const std::filesystem::path& file, std::size_t from_line) {
    return std::format(R"(read {{"path": {}, "offset": {}}})",
                       boost::json::serialize(boost::json::string(file.string())),
                       from_line);
}

namespace {

std::size_t count_lines(std::string_view s) {
    return static_cast<std::size_t>(std::ranges::count(s, '\n')) +
           (s.empty() || s.back() == '\n' ? 0 : 1);
}

} // namespace

std::string keep_ends(std::string_view text,
                      std::size_t limit,
                      const std::function<std::string(std::size_t, std::size_t)>& note,
                      const config::Scrubber* known) {
    if (text.size() <= limit) {
        return std::string(text);
    }
    // A first guess at the note's size: it names line numbers, which the cut only shortens.
    const auto room = [&](std::size_t from_line) {
        const auto n = note(from_line, text.size()).size();
        return limit > n ? limit - n : 0;
    };
    // Less the two line breaks that may go around the note.
    const auto budget = std::max<std::size_t>(room(count_lines(text)), 2) - 2;
    const auto head_bytes = std::min(kKeepHead, budget / 5);
    const auto tail_bytes = std::min(kKeepTail, budget - head_bytes);
    auto head = text.substr(0, simd::utf8_floor(text, head_bytes));
    // Whole lines where a line ends near the cut: the model reads lines, not bytes.
    if (const auto nl = head.rfind('\n');
        nl != std::string_view::npos && nl + 1 >= head.size() / 2) {
        head = head.substr(0, nl + 1);
    }
    head = config::first_bytes(text, head.size(), known);
    auto from = text.size() - std::min(tail_bytes, text.size());
    if (const auto nl = text.find('\n', from); nl < from + (text.size() - from) / 2) {
        from = nl + 1;
    }
    auto tail = config::last_bytes(text, text.size() - from, known);
    if (tail.size() < text.size() - from && tail.starts_with('\n')) {
        tail.remove_prefix(1); // of a key's last line
    }
    const auto from_line = count_lines(head) + (head.empty() || head.ends_with('\n') ? 1 : 0);
    const auto cut = text.size() - head.size() - tail.size();
    auto out = std::string(head);
    if (!out.empty() && !out.ends_with('\n')) {
        out += '\n';
    }
    auto line = note(from_line, cut);
    out += line;
    if (!tail.empty()) {
        out += '\n';
        out += tail;
    }
    // A limit below the note itself: the note alone, whole (the caller cuts it when it must).
    return out.size() > limit ? line : out;
}

namespace {

// Past `limit` the result keeps its head and tail (a command's exit line, a test's verdict) and
// the whole goes to a file the note names with the exact next call (true). When saving fails the
// note says so and to narrow the call (false).
bool bound(ToolResult& r, Ctx& ctx, std::size_t limit, std::string_view whole) {
    const auto id = ctx.call_id.empty() ? std::string("call") : ctx.call_id;
    auto saved = spill_text(ctx.scratch_dir / "out", id, whole);
    const auto lines = count_lines(whole);
    r.content = keep_ends(
        whole,
        limit,
        [&](std::size_t from_line, std::size_t bytes) {
            if (!saved) {
                return std::format("[left out: {} bytes from line {} of {}; saving it failed: {}. "
                                   "Narrow the call (a path, a filter, `| tail -n 200`) to see it]",
                                   bytes,
                                   from_line,
                                   lines,
                                   saved.error());
            }
            return std::format("[left out: {} bytes from line {} of {}; saved to {}; next: {}, or "
                               "grep {{\"pattern\": \"…\", \"path\": {}}}]",
                               bytes,
                               from_line,
                               lines,
                               saved->string(),
                               page_call(*saved, from_line),
                               boost::json::serialize(boost::json::string(saved->string())));
        },
        ctx.services.known());
    return saved.has_value();
}

} // namespace

boost::asio::awaitable<ToolResult>
Executor::call(std::string_view name, const boost::json::value& args, Ctx& ctx) {
    co_return (co_await dispatch(name, args, ctx)).result;
}

boost::asio::awaitable<Dispatched>
LocalExecutor::dispatch(std::string_view name, const boost::json::value& args, Ctx& ctx) {
    // Owned copies: the registry may change (an MCP server coming or going) while this call is
    // suspended, so nothing below may point into it.
    std::string tool_name(name);
    RunFn run;
    Args run_args;
    std::string note; // arguments repair dropped on purpose
    ToolResult r;
    try {
        auto repaired = repair(registry_, name, args, ctx.services.known());
        if (!repaired) {
            r = fail(repaired.error());
        } else {
            tool_name = repaired->tool->name;
            run = repaired->tool->run;
            run_args = std::move(repaired->args);
            note = std::move(repaired->note);
            if (!run) {
                r = fail(std::format("{} has no implementation", tool_name));
            }
        }
    } catch (const std::exception& e) {
        r = fail(std::format("{}: arguments could not be checked: {}", tool_name, e.what()));
    }
    if (!run) {
        r.content += ctx.agent.reminders->drain_block();
        co_return Dispatched{std::move(r), std::move(tool_name)};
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
    if (!note.empty()) {
        r.content += r.content.empty() ? note : "\n" + note;
    }
    // What reaches the model and lol.db is UTF-8 (a Latin-1 file, a cut line): one place for all.
    r.content = simd::valid_utf8(std::move(r.content));
    // The whole result is kept until it is bounded for the last time: every cut is taken from it.
    const auto whole = r.content.size();
    std::string original;
    bool saved = false;
    const auto shrink = [&](std::size_t limit) {
        if (original.empty()) {
            original = std::move(r.content);
        }
        saved = bound(r, ctx, limit, original);
    };
    if (const auto cap = result_cap_bytes(ctx.context_window); r.content.size() > cap) {
        shrink(cap);
    }
    // Whatever is returned is reserved against the step: what does not fit is cut to what was
    // granted, head and tail kept, the whole saved.
    if (ctx.step != nullptr && !ctx.step->take(r.content.size())) {
        // Cut to what was actually reserved: a parallel call may have taken bytes since it was
        // read, and no two calls may be granted the same ones.
        const auto granted = ctx.step->take_up_to(r.content.size());
        shrink(granted);
        // A pointer to the saved whole stays whole: it is the only way to the output. Without one
        // nothing passes the step.
        if (!saved && r.content.size() > granted) {
            r.content.resize(simd::utf8_floor(r.content, granted));
        }
    }
    if (r.content.size() < whole) {
        // Not shown whole: what the tool recorded as read was not read (an edit reads it first).
        for (const auto& path : r.forget_on_spill) {
            ctx.agent.files.forget(path);
        }
        r.forget_on_spill.clear();
    }
    r.content += ctx.agent.reminders->drain_block();
    co_return Dispatched{std::move(r), std::move(tool_name)};
}

} // namespace lol::tools
