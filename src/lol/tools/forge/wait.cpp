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
#include <span>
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
                                    "\"wait\", pr: {}}} starts again{}",
                                    handle->id,
                                    pr,
                                    errors,
                                    s.error(),
                                    pr,
                                    watcher.where));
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
            notify->push(std::format("pr wait {}: PR #{} is no longer pending\n{}{}{}",
                                     handle->id,
                                     pr,
                                     settled.text,
                                     watched,
                                     watcher.where));
            co_return;
        }
    } catch (const std::exception& e) {
        if (!handle->stop) {
            notify->push(std::format(
                "pr wait {}: PR #{} stopped: {}{}", handle->id, pr, e.what(), watcher.where));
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
    std::string where;           // Watcher::where
};

constexpr std::size_t kNamed = 8; // red jobs in one reminder

// For the reminder: what failed, and where to read why.
std::string told_red(const Merge& m,
                     const std::string& sha,
                     std::span<const Check> red,
                     const std::string& billing) {
    std::string names;
    std::string logs;
    std::set<std::int64_t> runs;
    for (const auto& c : red) {
        names += (names.empty() ? "" : ", ") + c.name;
        if (c.run_id == 0) { // no log on GitHub: its own words
            names += std::format(" ({}{}{})", c.title, c.title.empty() ? "" : " · ", c.link);
        } else if (runs.insert(c.run_id).second) {
            logs += std::format(
                "{}pr {{action: \"logs\", run: {}}}", logs.empty() ? " Why: " : ", ", c.run_id);
        }
    }
    return std::format(
        "PR #{} is merged, and {} is red at its merge commit {}: {}.{}{} Mend {} in a "
        "new PR before the next merge, or revert it. When that was red before this "
        "merge too (`gh run list --branch {}`), say so in the report{}",
        m.pr,
        m.base,
        sha.substr(0, 9),
        names,
        billing.empty() ? "" : std::format(" {}.", billing),
        logs.empty() ? "" : logs + ".",
        m.base,
        m.base,
        m.where);
}

// One that waits for an approval does not: nobody may be there to give it.
bool runs(const Check& c) {
    return c.state == CheckState::pending && c.conclusion != "WAITING";
}

// The commits merged after one, as they are now.
struct Later {
    // nullopt: nobody knows yet what it runs. Too new to have registered it all, or not read.
    std::vector<std::optional<PrFacts>> commits;
    std::string error;  // why one was not read
    std::string unread; // and which
};

asio::awaitable<Later> read_later(GhRunner& gh, const MergeWatch& watch, const Merge& merge) {
    // A push registers its runs within 70 s, most within 5.
    constexpr auto kRegistered = std::chrono::seconds(90);
    Later out;
    for (const auto& landing : gh.state().newer_than(watch)) {
        auto& commit = out.commits.emplace_back();
        if (gh.state().now() - landing.seen < kRegistered) {
            continue;
        }
        auto landed = co_await fetch_landed(gh, merge.repo, landing.sha, merge.base);
        if (watch.stop) {
            break; // the runner may be gone
        }
        if (landed) {
            commit = std::move(landed->facts);
        } else {
            out.error = std::move(landed.error());
            out.unread = landing.sha;
        }
    }
    co_return out;
}

// What became of a red check on the commits merged later. Their paths can start other workflows,
// and other jobs of the same one.
enum class Again : std::uint8_t {
    green,   // on one of them: nothing is left to mend
    to_come, // it runs on one, or its workflow does: a job that `needs` another registers after it
    no,      // none does: red, skipped, cancelled, never there, or it waits for an approval
};

Again again_on(const Later& later, const Check& c) {
    auto out = Again::no;
    for (const auto& f : later.commits) {
        if (!f) {
            out = Again::to_come;
            continue;
        }
        const auto same = std::ranges::find_if(f->checks, [&c](const Check& o) {
            return o.app == c.app && o.workflow_id == c.workflow_id && o.name == c.name;
        });
        if (same != f->checks.end() && same->state == CheckState::success) {
            return Again::green;
        }
        if (same != f->checks.end()
                ? runs(*same)
                : c.workflow_id != 0 &&
                      std::ranges::contains(f->open_runs, c.workflow_id, &OpenRun::workflow_id)) {
            out = Again::to_come;
        }
    }
    return out;
}

// The deploy, or the job that runs on the base branch alone: nobody asked for its result, so only
// a red one is worth a turn. Nothing is re-run here: a deploy that starts twice is no read.
//
// The rule: each red job is told once, at once when no commit merged later runs it again, else when
// it ended there without being green. The watch ends when nothing of its commit runs any more and
// nothing is held back; before that only at its deadline, when newer merges take its place or when
// GitHub cannot be read, and then it tells what it still holds. Never because it told something.
asio::awaitable<void> watch_loop(GhRunner* gh,
                                 std::shared_ptr<MergeWatch> watch,
                                 WaitTiming timing,
                                 Merge merge,
                                 std::shared_ptr<Reminders> notify) {
    const Done done{*watch};
    const auto& sha = watch->sha;
    std::vector<Check> held; // red, and a later commit may still turn it green
    std::set<std::pair<std::string, std::int64_t>> settled; // told, or green on a later commit
    std::string billing;                                    // why it is red, when that is it
    const auto tell = [&](std::span<const Check> red) {
        while (!red.empty()) {
            const auto part = red.first(std::min(red.size(), kNamed));
            notify->push(told_red(merge, sha, part, billing));
            for (const auto& c : part) {
                settled.emplace(c.name, c.job_id);
            }
            red = red.subspan(part.size());
        }
    };
    try {
        Looks looks(co_await asio::this_coro::executor, watch, timing, timing.first);
        // How many checks there were at the look before, when nothing ran. The same again and it
        // is over: a deploy that a workflow starts when it ends registers after that, and another
        // app's check is there before any workflow. Where the base had none, nobody waits for one.
        std::optional<std::size_t> quiet;
        if (merge.base_unchecked) {
            quiet = 0;
        }
        std::string lost; // why nobody looks any more
        while (co_await looks.next()) {
            if (watch->outdone || gh->state().now() - merge.at > kPendingStall) {
                break;
            }
            const auto landed = co_await fetch_landed(*gh, merge.repo, sha, merge.base);
            if (watch->stop) {
                co_return;
            }
            if (landed) {
                const auto d = decide(landed->facts, gh->state().now());
                billing = d.verdict == Verdict::billing ? d.reason : "";
                // A later push cancels what still ran for this commit, and has its own checks.
                const bool passed_by = !gh->state().newer_than(*watch).empty() ||
                                       (!landed->tip.empty() && landed->tip != sha);
                held.clear();
                std::ranges::copy_if(
                    landed->facts.checks, std::back_inserter(held), [&](const Check& c) {
                        return c.state == CheckState::failure &&
                               !settled.contains({c.name, c.job_id}) &&
                               !(passed_by && c.conclusion == "CANCELLED");
                    });
            }
            Later later;
            if (!held.empty()) {
                later = co_await read_later(*gh, *watch, merge);
                if (watch->stop) {
                    co_return;
                }
            }
            // What could be read counts, whatever else could not.
            std::vector<Check> red;
            for (auto& c : std::exchange(held, {})) {
                switch (again_on(later, c)) {
                case Again::green:
                    settled.emplace(c.name, c.job_id);
                    break;
                case Again::to_come:
                    held.push_back(std::move(c));
                    break;
                case Again::no:
                    red.push_back(std::move(c));
                    break;
                }
            }
            tell(red);
            if (!landed || !later.error.empty()) {
                if (const auto errors = looks.failed(); errors > 0) {
                    lost = std::format(
                        "the checks of PR #{} on {} after its merge could not be read {} times in "
                        "a row, and nothing watches them now; last error: {}. Look once: `gh run "
                        "list --commit {}`{}",
                        merge.pr,
                        merge.base,
                        errors,
                        landed ? later.error : landed.error(),
                        landed ? later.unread : sha,
                        merge.where);
                    break;
                }
                continue;
            }
            looks.worked();
            const auto& f = landed->facts;
            if (!held.empty() || !f.open_runs.empty() || std::ranges::any_of(f.checks, runs)) {
                quiet.reset();
            } else if (std::exchange(quiet, f.checks.size()) == f.checks.size()) {
                break;
            }
        }
        if (!watch->stop) {
            tell(held);
            if (!lost.empty()) {
                notify->push(std::move(lost));
            }
        }
    } catch (const std::exception& e) {
        if (!watch->stop) {
            tell(held);
            notify->push(std::format("the checks of PR #{} on {} after its merge are not watched "
                                     "any more: {}{}",
                                     merge.pr,
                                     merge.base,
                                     e.what(),
                                     merge.where));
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

Watcher::Watcher(const Ctx& ctx)
    : gh(ctx.services.gh)
    , executor(ctx.services.executor)
    , main(ctx.services.main_news ? ctx.services.main_news() : ctx.agent.reminders)
    , where(where_it_is(ctx)) {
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
                                    .base_unchecked = merged.base_unchecked,
                                    .where = watcher.where},
                              watcher.main),
                   asio::detached);
    return std::format("\nlol watches what {} runs on {} now: red wakes main, green says nothing. "
                       "Go on, and never poll it",
                       merged.merge_sha.substr(0, 9),
                       merged.base_ref);
}

} // namespace lol::tools::forge
