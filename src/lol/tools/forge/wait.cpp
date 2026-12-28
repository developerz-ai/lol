// pr wait (contracts § 3b): always background. Re-checks the PR with backoff and wakes the agent
// ONCE, through the reminders channel, when the verdict leaves pending. The model never polls.
// After a merge the same looks go to the merge commit on the base branch, and only red wakes.

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tasks.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

struct WaitTiming {
    std::chrono::milliseconds first;
    std::chrono::milliseconds max;
    int error_limit = 0;
};

// However the coroutine that holds this ends: the wait is over, and nobody waits for it any more.
struct Done {
    WaitHandle& h;

    explicit Done(WaitHandle& handle) : h(handle) {}

    Done(const Done&) = delete;
    Done& operator=(const Done&) = delete;
    Done(Done&&) = delete;
    Done& operator=(Done&&) = delete;

    ~Done() {
        h.done = true;
        h.let_go();
    }
};

// When to look again: the pause before a look, each longer than the last, and how many looks in a
// row failed. (The timing is a copy, so a wait that starts after the runner is gone never reads
// it.)
class Looks {
public:
    Looks(const asio::any_io_executor& ex,
          std::shared_ptr<WaitHandle> handle,
          WaitTiming timing,
          std::chrono::milliseconds before_first)
        : timer_(ex), handle_(std::move(handle)), timing_(timing), pause_(before_first) {}

    // Waits for the next look. False: the session is over, and with it the runner.
    asio::awaitable<bool> next() {
        timer_.expires_after(pause_);
        (void)co_await timer_.async_wait(asio::as_tuple(asio::use_awaitable));
        pause_ = std::min(std::max(pause_ * 2, timing_.first), timing_.max);
        co_return !handle_->stop;
    }

    void soon() { pause_ = timing_.first; }

    // How many in a row, once they are too many; else 0.
    int failed() { return ++errors_ >= timing_.error_limit ? errors_ : 0; }

    void worked() { errors_ = 0; }

private:
    asio::steady_timer timer_;
    std::shared_ptr<WaitHandle> handle_;
    WaitTiming timing_;
    std::chrono::milliseconds pause_;
    int errors_ = 0;
};

// Runs on services.executor. `handle->stop` is set when the session's forge state goes away; it is
// checked before the runner is first touched and after every suspension, before it is touched
// again or a reminder is posted.
asio::awaitable<void> wait_loop(GhRunner* gh,
                                std::shared_ptr<WaitHandle> handle,
                                WaitTiming timing,
                                std::int64_t pr,
                                std::filesystem::path cwd,
                                std::shared_ptr<Reminders> notify,
                                Watcher watcher) {
    const Done done{*handle};
    try {
        Looks looks(co_await asio::this_coro::executor, handle, timing, {});
        while (co_await looks.next()) {
            auto s = co_await fetch_status(*gh, pr, cwd);
            if (handle->stop) {
                co_return;
            }
            if (!s) {
                if (const auto errors = looks.failed(); errors > 0) {
                    notify->push(
                        std::format("pr wait {}: PR #{} could not be checked {} times in a "
                                    "row; last error: {}. Nothing waits for it now: pr {{action: "
                                    "\"wait\", pr: {}}} starts again",
                                    handle->id,
                                    pr,
                                    errors,
                                    s.error(),
                                    pr));
                    co_return;
                }
                continue;
            }
            looks.worked();
            if (s->decision.verdict == Verdict::pending) {
                continue;
            }
            const auto settled = co_await settle_status(*gh, *s, cwd);
            if (handle->stop) {
                co_return;
            }
            if (settled.rerunning) {
                looks.soon(); // GitHub needs a moment to show it as running
                continue;
            }
            // The merge queue took it from here: what it put on the base is this session's too.
            const auto& f = s->facts;
            const auto watched = f.state == "MERGED" && gh->state().merging(f.url)
                                     ? watch_merge(f, watcher)
                                     : std::string();
            notify->push(std::format("pr wait {}: PR #{} is no longer pending\n{}{}",
                                     handle->id,
                                     pr,
                                     settled.text,
                                     watched));
            co_return;
        }
    } catch (const std::exception& e) {
        if (!handle->stop) {
            notify->push(std::format("pr wait {}: PR #{} stopped: {}", handle->id, pr, e.what()));
        }
    }
}

// What a merge put on its base branch.
struct Merge {
    std::int64_t pr = 0;
    Repo repo;
    std::string base;
    TimePoint at;
    bool base_unchecked = false; // before it: PrFacts
};

// `https://github.com/acme/widget/pull/12`
std::optional<Repo> repo_of(std::string_view pr_url) {
    std::array<std::string, 3> parts;
    auto rest = pr_url.substr(std::min(pr_url.size(), pr_url.find("://"))); // npos: nothing
    rest.remove_prefix(std::min<std::size_t>(rest.size(), 3));
    for (auto& part : parts) {
        const auto slash = rest.find('/');
        if (slash == rest.npos || slash == 0) {
            return std::nullopt;
        }
        part = rest.substr(0, slash);
        rest.remove_prefix(slash + 1);
    }
    return Repo{.host = parts[0], .owner = parts[1], .name = parts[2]};
}

// For the reminder: what failed, and where to read why.
std::string told_red(const Merge& m,
                     const std::string& sha,
                     const std::vector<Check>& red,
                     const std::string& billing) {
    constexpr std::size_t kNamed = 8;
    std::string names;
    std::string logs;
    std::set<std::int64_t> runs;
    for (const auto& c : red | std::views::take(kNamed)) {
        names += (names.empty() ? "" : ", ") + c.name;
        if (c.run_id == 0) { // no log on GitHub: its own words
            names += std::format(" ({}{}{})", c.title, c.title.empty() ? "" : " · ", c.link);
        } else if (runs.insert(c.run_id).second) {
            logs += std::format(
                "{}pr {{action: \"logs\", run: {}}}", logs.empty() ? " Why: " : ", ", c.run_id);
        }
    }
    if (red.size() > kNamed) {
        names += std::format(" (+{} more)", red.size() - kNamed);
    }
    return std::format(
        "PR #{} is merged, and {} is red at its merge commit {}: {}.{}{} Mend {} in a "
        "new PR before the next merge, or revert it. When that was red before this "
        "merge too (`gh run list --branch {}`), say so in the report",
        m.pr,
        m.base,
        sha.substr(0, 9),
        names,
        billing.empty() ? "" : std::format(" {}.", billing),
        logs.empty() ? "" : logs + ".",
        m.base,
        m.base);
}

bool still_runs(const PrFacts& f) {
    return !f.open_runs.empty() ||
           std::ranges::contains(f.checks, CheckState::pending, &Check::state);
}

// How a check of one commit stands on a later one. Another commit's paths can start other
// workflows, and other jobs of the same one.
enum class Again : std::uint8_t {
    no,      // not there, or skipped: what it said of the first commit stands
    to_come, // it runs, or its workflow does: a job that `needs` another is no check before that
    ended,   // its result there is the one that counts
};

Again again_on(const PrFacts& later, const Check& c) {
    const auto same = std::ranges::find_if(later.checks, [&c](const Check& o) {
        return o.app == c.app && o.workflow_id == c.workflow_id && o.name == c.name;
    });
    if (same != later.checks.end()) {
        return same->state == CheckState::pending   ? Again::to_come
               : same->state == CheckState::skipped ? Again::no
                                                    : Again::ended;
    }
    return c.workflow_id != 0 &&
                   std::ranges::contains(later.open_runs, c.workflow_id, &OpenRun::workflow_id)
               ? Again::to_come
               : Again::no;
}

// The deploy, or the job that runs on the base branch alone: nobody asked for its result, so only
// a red one is worth a turn. Nothing is re-run here: a deploy that starts twice is no read.
asio::awaitable<void> watch_loop(GhRunner* gh,
                                 std::shared_ptr<MergeWatch> watch,
                                 WaitTiming timing,
                                 Merge merge,
                                 std::shared_ptr<Reminders> notify) {
    // A push registers its runs within 70 s, most within 5: the second look, after 90 s, has them
    // all. Where the commit before had none either, nobody waits for that.
    constexpr auto kRegistered = std::chrono::seconds(90);

    const Done done{*watch};
    const auto& sha = watch->sha;
    try {
        Looks looks(co_await asio::this_coro::executor, watch, timing, timing.first);
        bool passed = false; // at the look before
        bool empty = merge.base_unchecked;
        std::vector<Check> held; // red at the last look, and a newer commit may run it again
        std::string billing;     // why, when that is it
        std::set<std::pair<std::string, std::int64_t>> told;
        const auto tell = [&](const std::vector<Check>& red) {
            if (!red.empty()) {
                notify->push(told_red(merge, sha, red, billing));
            }
            for (const auto& c : red) {
                told.emplace(c.name, c.job_id);
            }
        };
        while (co_await looks.next()) {
            if (watch->outdone || gh->state().now() - merge.at > kPendingStall) {
                tell(held);
                co_return;
            }
            auto landed = co_await fetch_landed(*gh, merge.repo, sha, merge.base);
            if (watch->stop) {
                co_return;
            }
            const auto unread = [&](const std::string& why) {
                const auto errors = looks.failed();
                if (errors > 0) {
                    tell(held);
                    notify->push(std::format(
                        "the checks of PR #{} on {} after its merge could not be read {} times in "
                        "a row, and nothing watches them now; last error: {}. Look once: `gh run "
                        "list --commit {}`",
                        merge.pr,
                        merge.base,
                        errors,
                        why,
                        sha));
                }
                return errors > 0;
            };
            if (!landed) {
                if (unread(landed.error())) {
                    co_return;
                }
                continue;
            }
            // A commit can be older than its merge (it sat in a queue): its checks start now.
            landed->facts.head_seen = merge.at;
            held.clear();
            const auto& f = landed->facts;
            if (f.checks.empty() && f.open_runs.empty()) {
                looks.worked();
                if (std::exchange(empty, true)) {
                    co_return; // nothing runs on this branch for it
                }
                continue;
            }
            const auto d = decide(f, gh->state().now());
            if (d.verdict == Verdict::green) {
                looks.worked();
                // Twice: a deploy that a workflow starts when it is over registers after that, and
                // another app's check is there before any workflow.
                if (std::exchange(passed, true)) {
                    co_return;
                }
                continue;
            }
            passed = false;
            if (d.verdict == Verdict::pending) {
                looks.worked();
                continue;
            }
            if (d.verdict == Verdict::stalled) {
                co_return;
            }
            billing = d.verdict == Verdict::billing ? d.reason : "";
            const auto newer = gh->state().newer_than(*watch);
            // A later push cancels what still ran for this commit, and has its own checks.
            const bool passed_by = newer || (!landed->tip.empty() && landed->tip != sha);
            std::vector<Check> red;
            std::ranges::copy_if(f.checks, std::back_inserter(red), [&](const Check& c) {
                return c.state == CheckState::failure && !told.contains({c.name, c.job_id}) &&
                       !(passed_by && c.conclusion == "CANCELLED");
            });
            if (newer && !red.empty()) {
                held = red; // until the newer one is known to run it, or not
                if (gh->state().now() - newer->seen < kRegistered) {
                    looks.worked();
                    continue;
                }
                const auto later = co_await fetch_landed(*gh, merge.repo, newer->sha, merge.base);
                if (watch->stop) {
                    co_return;
                }
                if (!later) {
                    if (unread(later.error())) {
                        co_return;
                    }
                    continue;
                }
                const auto stands = [&](Again how) {
                    return [&, how](const Check& c) { return again_on(later->facts, c) != how; };
                };
                std::erase_if(held, stands(Again::to_come));
                std::erase_if(red, stands(Again::no));
            }
            looks.worked();
            tell(red);
            if (held.empty() && (!told.empty() || !still_runs(f))) {
                co_return;
            }
        }
    } catch (const std::exception& e) {
        if (!watch->stop) {
            notify->push(std::format("the checks of PR #{} on {} after its merge are not watched "
                                     "any more: {}",
                                     merge.pr,
                                     merge.base,
                                     e.what()));
        }
    }
}

WaitTiming timing_of(const ForgeState& state) {
    return {
        .first = state.wait_first, .max = state.wait_max, .error_limit = state.wait_error_limit};
}

} // namespace

asio::awaitable<ToolResult> pr_wait_action(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    auto pr = co_await resolve_pr(*gh, opt_int(args, "pr"), ctx.cwd);
    if (!pr) {
        co_return fail(pr.error());
    }
    auto id = ctx.services.tasks.next_id();
    auto handle = gh->state().add_wait(id);
    handle->hold(Reminders::expect(ctx.agent.reminders, true));
    asio::co_spawn(ctx.services.executor,
                   wait_loop(gh,
                             std::move(handle),
                             timing_of(gh->state()),
                             *pr,
                             ctx.cwd,
                             ctx.agent.reminders,
                             Watcher(ctx)),
                   asio::detached);
    co_return ok(std::format("task {} waits on PR #{}; one reminder with the new status arrives "
                             "when its verdict leaves pending. Keep working meanwhile, or end your "
                             "turn if nothing else can go on: it wakes you. Never poll.",
                             id,
                             *pr));
}

Watcher::Watcher(const Ctx& ctx)
    : gh(ctx.services.gh)
    , executor(ctx.services.executor)
    , main(ctx.services.main_news ? ctx.services.main_news() : ctx.agent.reminders) {
}

std::string watch_merge(const PrFacts& merged, const Watcher& watcher) {
    auto repo = repo_of(merged.url);
    if (merged.merge_sha.empty() || merged.base_ref.empty() || !repo) {
        return {};
    }
    auto& state = watcher.gh->state();
    // Not as a `pr wait`: a turn that ends between two PRs does not sit out the first one's deploy.
    auto held = Reminders::expect_merged(
        watcher.main,
        {.what = std::format("what PR #{} started on {}", merged.number, merged.base_ref),
         .until = std::chrono::steady_clock::now() + state.merge_hold});
    const auto now = state.now();
    auto watch = state.add_watch(
        std::format("{}/{}/{} {}", repo->host, repo->owner, repo->name, merged.base_ref),
        {.sha = merged.merge_sha, .merged = merged.merged.value_or(now)},
        std::move(held));
    if (!watch) {
        return {};
    }
    asio::co_spawn(watcher.executor,
                   watch_loop(watcher.gh,
                              std::move(watch),
                              timing_of(state),
                              Merge{.pr = merged.number,
                                    .repo = std::move(*repo),
                                    .base = merged.base_ref,
                                    .at = now,
                                    .base_unchecked = merged.base_unchecked},
                              watcher.main),
                   asio::detached);
    return std::format("\nlol watches what {} runs on {} now: red wakes main, green says nothing. "
                       "Go on, and never poll it",
                       merged.merge_sha.substr(0, 9),
                       merged.base_ref);
}

} // namespace lol::tools::forge
