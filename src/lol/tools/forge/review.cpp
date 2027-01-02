// A PR that waits for nothing but a person's review (contracts § 3b). lol looks at it far apart,
// which costs no model, and wakes main once there is something to do: the review came, somebody of
// the repository wrote, or the PR went red or into a conflict meanwhile. What main was shown by any
// `pr` call is no news, and neither is a stranger's word: on a public repository anybody can write.
// It goes on after that, for the next round, until lol merges the PR or somebody is done with it.

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/looks.hpp"
#include "lol/tools/state.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

struct Waiting {
    std::int64_t pr = 0;
    std::string url;
    std::filesystem::path cwd;
};

// Something main has not been shown: ForgeState::note_told's two, and the words for it.
struct News {
    std::string what;
    std::string state;
    std::string line;

    bool operator==(const News&) const = default;
};

struct Seen {
    Status status;
    std::vector<News> news;
    std::string text; // the status in words, when there is news
};

bool waits(const PrFacts& f) {
    return f.review_decision == "REVIEW_REQUIRED" || f.review_decision == "CHANGES_REQUESTED";
}

// The verdict as what main is told of a PR; the last one counts.
News verdict_of(const Status& s) {
    const auto& [verdict, reason, rule] = s.decision;
    return {.what = "verdict " + s.facts.url,
            .state = std::format("{} {} {}", to_string(verdict), rule, s.facts.head_sha),
            .line = std::format("- {}: {}", to_string(verdict), reason)};
}

// Is the verdict itself something to do? Threads and requested changes are told by who wrote them,
// and a head that is behind its base is updated once, when the review is there.
bool to_do(const Status& s) {
    const auto& f = s.facts;
    switch (s.decision.verdict) {
    case Verdict::green:
        return !waits(f);
    case Verdict::unmergeable:
        return f.mergeable == "CONFLICTING" || f.merge_state == "DIRTY" ||
               (f.merge_state == "BEHIND" && !f.draft && !waits(f));
    case Verdict::failing:
    case Verdict::infra:
    case Verdict::stalled:
    case Verdict::billing:
    case Verdict::no_ci:
        return true;
    case Verdict::pending:
    case Verdict::threads:
        break;
    }
    return false;
}

// How many comments an open thread had with the last one of somebody lol listens to, when nobody
// answered that; else 0.
std::size_t asked_at(const ReviewThread& t) {
    if (t.resolved || t.last_ours) {
        return 0;
    }
    if (t.comments_total > t.comments.size() && !t.newest.outsider) {
        return t.comments_total;
    }
    for (auto n = t.comments.size(); n > 0 && !t.comments[n - 1].ours; --n) {
        if (!t.comments[n - 1].outsider) {
            return n;
        }
    }
    return 0;
}

asio::awaitable<std::expected<Seen, std::string>> look(GhRunner& gh, const Waiting& pr) {
    auto s = co_await fetch_status(gh, pr.pr, pr.cwd);
    if (!s) {
        co_return std::unexpected(s.error());
    }
    Seen out{.status = std::move(*s), .news = {}, .text = {}};
    const auto& f = out.status.facts;
    if (f.state != "OPEN") {
        co_return out;
    }
    const auto add = [&](News news) {
        if (!gh.state().told(news.what, news.state)) {
            out.news.push_back(std::move(news));
        }
    };
    for (const auto& r : f.reviews) {
        add({.what = r.id,
             .state = {},
             .line = std::format("- {} {}{}{}",
                                 r.author,
                                 r.changes ? "requests changes" : "reviewed it",
                                 r.said.empty() ? "" : ": ",
                                 r.said)});
    }
    for (const auto& u : f.unanswered) {
        add({.what = u.id,
             .state = u.updated,
             .line = std::format("- {} wrote ({}): {}", u.author, u.id, u.said)});
    }
    if (f.unresolved_threads > 0) {
        const auto threads = co_await fetch_threads(gh, pr.pr, pr.cwd);
        if (!threads) {
            co_return std::unexpected(threads.error());
        }
        for (const auto& t : *threads) {
            if (const auto at = asked_at(t); at > 0) {
                const auto& by = at > t.comments.size() ? t.newest : t.comments[at - 1];
                add({.what = t.id,
                     .state = std::to_string(at),
                     .line =
                         std::format("- {} in the thread at {}:{}", by.author, t.path, t.line)});
            }
        }
    }
    const bool acts = to_do(out.status);
    if (acts) {
        add(verdict_of(out.status));
    }
    if (!out.news.empty()) {
        auto settled = co_await settle_status(gh, out.status, pr.cwd);
        out.text = std::move(settled.text);
        if (settled.rerunning && acts) {
            std::erase(out.news, verdict_of(out.status));
        }
    }
    co_return out;
}

// For main: what is new, the status, and what to do about it.
std::string told(const Seen& seen, const std::string& where) {
    const auto& f = seen.status.facts;
    std::string out = std::format("PR #{} waited for a review, and there is news:", f.number);
    for (const auto& n : seen.news) {
        out += "\n" + n.line;
    }
    const bool words = seen.news.front().what != verdict_of(seen.status).what;
    const auto verdict = seen.status.decision.verdict;
    out += std::format("\n{}\n", seen.text);
    if (!words && !waits(f) && (verdict == Verdict::green || f.merge_state == "BEHIND")) {
        out += std::format("Merge it: pr_write {{action: \"merge\", pr: {}}}", f.number);
    } else {
        out += std::format(
            "Do what is asked or say why not (pr {{action: \"threads\", pr: {0}}}), push, wait for "
            "CI, answer and resolve, then pr_write {{action: \"merge\", pr: {0}}}. When it waits "
            "for a review again, end your turn: lol watches on",
            f.number);
    }
    return out + where;
}

// Runs on services.executor; `watch->stop` as in wait.cpp.
asio::awaitable<void> review_loop(GhRunner* gh,
                                  std::shared_ptr<ReviewWatch> watch,
                                  WaitTiming timing,
                                  TimePoint until,
                                  Waiting pr,
                                  Watcher watcher) {
    const Done done{*watch};
    const auto repo = watch->of_project ? std::nullopt : repo_of(pr.url);
    const auto name = repo ? std::format("PR {}/{}#{}", repo->owner, repo->name, pr.pr)
                           : std::format("PR #{}", pr.pr);
    InReview now{.pr = pr.pr,
                 .url = pr.url,
                 .head_sha = {},
                 .state = std::string(kWaitsForReview),
                 .said = {}};
    const auto tell = [&](std::string state, std::string said) {
        if (now.state != state || !said.empty()) {
            now.state = std::move(state);
            now.said = std::move(said);
            gh->state().on_review(now);
        }
    };
    try {
        std::vector<News> held; // at the look before: somebody may still be writing
        bool lost = false;      // GitHub cannot be read, and the user knows
        Looks looks(co_await asio::this_coro::executor, watch, timing, timing.first);
        while (co_await looks.next()) {
            const bool last = gh->state().now() >= until; // a machine that slept looks once more
            const auto seen = co_await look(*gh, pr);
            if (watch->stop) {
                co_return;
            }
            if (!seen) {
                if (const auto errors = looks.failed(); errors > 0 && !std::exchange(lost, true)) {
                    tell(now.state,
                         std::format("{} waits for a review, and GitHub could not be read {} times "
                                     "in a row. lol goes on looking; the last error: {}",
                                     name,
                                     errors,
                                     seen.error()));
                }
            } else {
                looks.worked();
                lost = false;
                const auto& f = seen->status.facts;
                now.head_sha = f.head_sha;
                if (f.state != "OPEN") {
                    const std::string state = f.state == "MERGED" ? "merged" : "closed";
                    tell(state,
                         std::format("{} waited for a review and was {} on GitHub", name, state));
                    co_return;
                }
                tell(std::string(waits(f) ? kWaitsForReview : "open"), {});
                if (seen->news != held) {
                    held = seen->news;
                    looks.soon();
                } else if (!held.empty()) {
                    for (const auto& n : std::exchange(held, {})) {
                        gh->state().note_told(n.what, n.state);
                    }
                    watcher.main->push(told(*seen, watcher.where));
                }
            }
            if (last && held.empty()) {
                tell("open",
                     std::format(
                         "{} has waited for a review for {} days: lol looks no more. Once "
                         "it has one, say \"go on\"",
                         name,
                         std::chrono::floor<std::chrono::days>(gh->state().review_most).count()));
                co_return;
            }
        }
    } catch (const std::exception& e) {
        if (!watch->stop) {
            tell("open", std::format("{} is not watched any more: {}", name, e.what()));
        }
    }
}

// False: kMostReviews others are watched.
bool start(const Watcher& watcher, Waiting pr) {
    auto& state = watcher.gh->state();
    if (watcher.where.empty() && !state.home.empty()) {
        pr.cwd = state.home;
    }
    auto watch = state.add_review(pr.url, watcher.where.empty());
    if (!watch) {
        return std::ranges::contains(state.in_review(), pr.url);
    }
    state.on_review({.pr = pr.pr,
                     .url = pr.url,
                     .head_sha = {},
                     .state = std::string(kWaitsForReview),
                     .said = {}});
    asio::co_spawn(watcher.executor,
                   review_loop(watcher.gh,
                               std::move(watch),
                               {.first = state.review_first,
                                .max = state.review_max,
                                .error_limit = state.wait_error_limit},
                               state.now() + state.review_most,
                               std::move(pr),
                               watcher),
                   asio::detached);
    return true;
}

} // namespace

void note_shown(ForgeState& state, const Status& s) {
    auto [what, verdict, line] = verdict_of(s);
    state.note_told(what, verdict);
    for (const auto& r : s.facts.reviews) {
        state.note_told(r.id, {});
    }
}

std::string
watch_review(const Status& s, const Watcher& watcher, const std::filesystem::path& cwd) {
    auto& state = watcher.gh->state();
    const auto& f = s.facts;
    if (!state.on_review) {
        return {};
    }
    note_shown(state, s);
    for (const auto& u : f.unanswered) { // the status lists them
        state.note_told(u.id, u.updated);
    }
    return start(watcher, {.pr = f.number, .url = f.url, .cwd = cwd})
               ? std::format(
                     "lol watches #{} from now on, and wakes main when a person of the "
                     "repository approves it, asks for changes or comments. Report that it "
                     "waits for a review and that lol goes on by itself then, as long as it "
                     "stays open",
                     f.number)
               : std::format("lol watches {} PRs that wait for a review already, and not this one: "
                             "report that somebody has to say \"go on\" once #{} has its review",
                             ForgeState::kMostReviews,
                             f.number);
}

void watch_reviews_again(const Watcher& watcher, const ReviewsKept& kept) {
    auto& state = watcher.gh->state();
    if (!state.on_review) {
        return;
    }
    for (const auto& [what, updated] : kept.told) {
        state.note_told(what, updated);
    }
    for (const auto& url : kept.prs) {
        const auto number = std::string_view(url).substr(url.rfind('/') + 1); // npos + 1: all of it
        std::int64_t pr = 0;
        (void)std::from_chars(number.data(), number.data() + number.size(), pr);
        if (pr > 0) {
            (void)start(watcher, {.pr = pr, .url = url, .cwd = {}});
        }
    }
}

} // namespace lol::tools::forge
