// pr_wait (contracts § 3b): always background. Re-checks the PR with backoff and wakes the agent
// ONCE, through the reminders channel, when the verdict leaves pending. The model never polls.

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tasks.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <format>
#include <utility>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

struct WaitTiming {
    std::chrono::milliseconds first;
    std::chrono::milliseconds max;
    int error_limit = 0;
};

// Runs on services.executor. `handle->stop` is set when the session's forge state goes away; it is
// checked before the runner is first touched and after every suspension, before it is touched
// again or a reminder is posted. (The timing is copied at spawn, so a wait that starts after the
// runner is gone never reads it.)
asio::awaitable<void> wait_loop(GhRunner* gh,
                                std::shared_ptr<WaitHandle> handle,
                                WaitTiming timing,
                                std::int64_t pr,
                                std::filesystem::path cwd,
                                std::shared_ptr<Reminders> notify) {
    struct Done {
        WaitHandle& h;

        explicit Done(WaitHandle& handle) : h(handle) {}

        Done(const Done&) = delete;
        Done& operator=(const Done&) = delete;
        Done(Done&&) = delete;
        Done& operator=(Done&&) = delete;

        ~Done() { h.done = true; }
    };

    const Done done{*handle};

    try {
        asio::steady_timer timer(co_await asio::this_coro::executor);
        auto interval = timing.first;
        const auto max = timing.max;
        const auto limit = timing.error_limit;
        int errors = 0;
        for (bool first = true;; first = false) {
            if (!first) {
                timer.expires_after(interval);
                (void)co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
                interval = std::min(interval * 2, max);
            }
            if (handle->stop) {
                co_return;
            }
            auto s = co_await fetch_status(*gh, pr, cwd);
            if (handle->stop) {
                co_return;
            }
            if (!s) {
                if (++errors >= limit) {
                    notify->push(
                        std::format("pr_wait {}: PR #{} could not be checked {} times in a "
                                    "row; last error: {}",
                                    handle->id,
                                    pr,
                                    errors,
                                    s.error()));
                    co_return;
                }
                continue;
            }
            errors = 0;
            if (s->decision.verdict == Verdict::pending) {
                continue;
            }
            auto text = co_await settle_status(*gh, *s, cwd);
            if (handle->stop) {
                co_return;
            }
            notify->push(
                std::format("pr_wait {}: PR #{} is no longer pending\n{}", handle->id, pr, text));
            co_return;
        }
    } catch (const std::exception& e) {
        if (!handle->stop) {
            notify->push(std::format("pr_wait {}: PR #{} stopped: {}", handle->id, pr, e.what()));
        }
    }
}

asio::awaitable<ToolResult> run_pr_wait(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    if (gh == nullptr) {
        co_return no_gh();
    }
    auto pr = co_await resolve_pr(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!pr) {
        co_return fail(pr.error());
    }
    auto id = ctx.services.tasks.next_id();
    auto handle = gh->state().add_wait(id);
    const WaitTiming timing{.first = gh->state().wait_first,
                            .max = gh->state().wait_max,
                            .error_limit = gh->state().wait_error_limit};
    asio::co_spawn(ctx.services.executor,
                   wait_loop(gh, std::move(handle), timing, *pr, ctx.cwd, ctx.agent.reminders),
                   asio::detached);
    co_return ok(std::format("task {} waits on PR #{}; one reminder with the new pr_status arrives "
                             "when its verdict leaves pending. Keep working meanwhile; never poll.",
                             id,
                             *pr));
}

} // namespace

constexpr std::string_view kSchema = R"json({
    "type": "object",
    "properties": {
        "pr": {
            "type": "integer",
            "description": "PR number (default: the current branch's PR)"
        }
    }
})json";

Tool pr_wait_tool() {
    return Tool{
        .name = "pr_wait",
        .description =
            "Wait for a PR's checks in the background (default: the current branch's PR). Returns "
            "a task_id at once; you are woken once, with the new pr_status, when the verdict "
            "leaves pending (stalled = no checks for 15 min or pending > 2 h). Never poll.",
        .schema = schema(kSchema),
        .run = run_pr_wait,
    };
}

} // namespace lol::tools::forge
