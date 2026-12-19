// A run of days in minutes: the real binary, a clock that goes 2000 times faster, hundreds of
// steps, dozens of compactions, subagents (task calls), ten PRs opened and merged, outages, cut
// replies, a usage limit, and one kill -9 in the middle. `bin/soak` runs the long version
// (LOL_SOAK_STEPS).
#include "../support/sanitized.hpp" // shared with the unit tests
#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/long_run.hpp"
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr auto kModel = "claude-soak-1";
constexpr int kSpeed = 2000;
constexpr int kWindow = 50'000; // tokens: compacts every few steps
constexpr std::string_view kGoal = "SOAK-GOAL: run every step once";
constexpr std::string_view kDoneWhen = "every step is in log.txt";
constexpr std::string_view kTodo = "TODO-ITEM that a summary forgets";
constexpr std::string_view kHive = "SOAK-HIVE";
constexpr std::string_view kSubagentMarker = "agent on a team run by a coordinator";
constexpr int kPrs = 10;

int steps_from_env() {
    const char* const set = std::getenv("LOL_SOAK_STEPS"); // NOLINT(concurrency-mt-unsafe)
    const std::string_view text{set != nullptr ? set : ""};
    int steps = 0;
    (void)std::from_chars(text.data(), text.data() + text.size(), steps);
    return steps > 0 ? steps : 300;
}

// The highest step whose result the request carries: the model's only memory, so a request that
// is asked again, or comes from a resumed lol, gets the answer it would have got.
int last_step(std::string_view body) {
    constexpr std::string_view kId = R"("tool_use_id":"s)";
    int last = 0;
    for (auto at = body.find(kId); at != std::string_view::npos; at = body.find(kId, at + 1)) {
        int step = 0;
        const auto digits = body.substr(at + kId.size(), 9);
        (void)std::from_chars(digits.data(), digits.data() + digits.size(), step);
        last = std::max(last, step);
    }
    return last;
}

// A reply; one to the agent reports the request's size as its input, as a provider does, so
// that lol sees the window fill and compacts.
HttpResponse sse(const std::vector<Block>& blocks, std::size_t request_bytes = 0) {
    return sized_sse(blocks, kModel, request_bytes);
}

HttpResponse error(int status, std::string_view type, std::string_view message) {
    return HttpResponse{
        .status = status,
        .body = std::format(
            R"({{"type":"error","error":{{"type":"{}","message":"{}"}}}})", type, message)};
}

// The model and everything that goes wrong with it. Called by one request at a time.
class Days {
public:
    explicit Days(int steps) : steps_(steps) {}

    HttpResponse answer(const HttpRequest& q) {
        const std::scoped_lock lock(mutex_);
        if (q.method == "GET") {
            return HttpResponse{
                .body =
                    std::format(R"({{"data":[{{"id":"{}","type":"model","context_length":{}}}]}})",
                                kModel,
                                kWindow)};
        }
        if (auto fault = this->fault(q)) {
            return std::move(*fault);
        }
        if (q.body.contains("You are the judge of an autonomous engineering run")) {
            judged_goal_ = q.body.contains(kGoal) && q.body.contains(kDoneWhen);
            return sse({Say{
                judged_goal_ ? R"({"verdict":"met","gaps":[],"progress":true})"
                             : R"({"verdict":"not_met","gaps":["goal lost"],"progress":true})"}});
        }
        if (q.body.contains("Summarise this session so an agent")) {
            // A history past the compact model's input goes in parts, then one merge.
            compactions_ += q.body.contains("This is part ") ? 0 : 1;
            return sse({Say{"## Goal\nsomething\n## Next step\ngo on"}}); // the worst of summaries
        }
        if (q.body.contains("Write a progress pulse")) {
            return sse({Say{"done some\nnow more\nnext the rest\nETA ~30 min (±5)"}});
        }
        if (q.body.contains(kSubagentMarker) && q.body.contains(kHive)) {
            ++hive_;
            return sse({Say{"Status: done\nLooked around: nothing to change."}});
        }
        const auto step = last_step(q.body) + 1;
        if (q.body.contains("Summary of the session so far") && step > 2 &&
            !(q.body.contains(kGoal) && q.body.contains(kDoneWhen) && q.body.contains(kTodo))) {
            ++forgotten_;
        }
        reached_ = std::max(reached_, step);
        return sse(turn(step), q.body.size());
    }

    [[nodiscard]] int reached() const {
        const std::scoped_lock lock(mutex_);
        return reached_;
    }

    struct Seen {
        int compactions = 0;
        int outages = 0;
        int cuts = 0;
        int limits = 0;
        int forgotten = 0; // requests after a compaction without goal, done-when or todo list
        int hive = 0;      // subagent requests
        bool judged_goal = false;
    };

    [[nodiscard]] Seen seen() const {
        const std::scoped_lock lock(mutex_);
        return {compactions_, outages_, cuts_, limits_, forgotten_, hive_, judged_goal_};
    }

private:
    std::optional<HttpResponse> fault(const HttpRequest& q) {
        if (down_ > 0) {
            --down_;
            return error(503, "api_error", "busy");
        }
        ++calls_;
        if (calls_ % 67 == 0) { // past the quick tries, so it is an outage
            ++outages_;
            down_ = 11;
            return error(529, "overloaded_error", "overloaded");
        }
        if (calls_ % 31 == 0 && !q.body.contains("You are the judge")) {
            ++cuts_;
            auto reply = sse({Say{"A reply that is cut off in the middle"}});
            reply.reset_after = reply.body.find("content_block_stop");
            return reply;
        }
        if (calls_ % 211 == 0) {
            ++limits_;
            const auto real = std::chrono::system_clock::now();
            const auto lol_now = lol_started_ + ((real - lol_started_) * kSpeed);
            return error(429,
                         "rate_limit_error",
                         std::format("session limit reached, resets at {:%FT%TZ}",
                                     std::chrono::floor<std::chrono::seconds>(lol_now + 1h)));
        }
        return std::nullopt;
    }

    std::vector<Block> turn(int step) const {
        const auto id = std::format("s{}", step);
        if (step > steps_) {
            return {Say{"All steps ran.\nChanged: log.txt.\nVerified: the steps ran.\n"
                        "Deferred: nothing.\nNext: nothing."}};
        }
        if (step == 1) {
            return {Call{id, "done_when", std::format(R"({{"items":["{}"]}})", kDoneWhen)}};
        }
        if (step == 2) {
            return {Call{
                id,
                "todo",
                std::format(R"({{"items":[{{"text":"{}","status":"in_progress"}}]}})", kTodo)}};
        }
        if (step == 3) {
            return {Call{
                id, "bash", R"({"command":"git worktree add -q -b side .claude/worktrees/side"})"}};
        }
        if (const auto pr = pr_at(step)) {
            if (pr->second) {
                return {Call{
                    id, "pr_write", std::format(R"({{"action":"merge","pr":{}}})", pr->first)}};
            }
            return {Call{id,
                         "pr_write",
                         std::format(R"({{"action":"create","title":"soak {}","body":"Step {}."}})",
                                     pr->first,
                                     step)}};
        }
        if (step % 17 == 0) {
            return {Call{
                id,
                "task",
                std::format(R"({{"role":"worker","prompt":"{} {}: look around"}})", kHive, step)}};
        }
        if (step % 23 == 0) {
            return {Call{id, "bash", R"({"command":"true","background":true})"}};
        }
        if (step % 11 == 0) {
            return {
                Call{id,
                     "write",
                     std::format(R"({{"path":"file{}.txt","content":"{}\n"}})", step % 7, step)}};
        }
        // Long output, so that the window fills.
        return {Call{id,
                     "bash",
                     std::format(R"({{"command":"echo {} >> log.txt; seq {} {}"}})",
                                 step,
                                 step * 10'000LL,
                                 (step * 10'000LL) + 2000)}};
    }

    // The PR (1-based) step opens, or merges (second = true): ten PRs spread over the run.
    [[nodiscard]] std::optional<std::pair<int, bool>> pr_at(int step) const {
        const int every = std::max(6, steps_ / kPrs);
        const int at = step - 4; // after the done-when, the todo and the worktree
        if (at < 0 || at % every > 1 || at / every >= kPrs) {
            return std::nullopt;
        }
        return std::pair{(at / every) + 1, at % every == 1};
    }

public:
    [[nodiscard]] bool logs(int step) const {
        return step > 3 && step % 23 != 0 && step % 11 != 0 && step % 17 != 0 && !pr_at(step);
    }

    void lol_starts() {
        const std::scoped_lock lock(mutex_);
        lol_started_ = std::chrono::system_clock::now();
    }

private:
    mutable std::mutex mutex_;
    int steps_;
    int calls_ = 0;
    int down_ = 0;
    int reached_ = 0;
    int compactions_ = 0;
    int outages_ = 0;
    int cuts_ = 0;
    int limits_ = 0;
    int forgotten_ = 0;
    int hive_ = 0;
    bool judged_goal_ = false;
    std::chrono::system_clock::time_point lol_started_ = std::chrono::system_clock::now();
};

struct Sample {
    int step = 0;
    std::size_t rss_kb = 0;
    std::size_t fds = 0;
};

Sample sample(pid_t pid, int step) {
    Sample s{.step = step};
    const auto proc = std::filesystem::path("/proc") / std::to_string(pid);
    std::ifstream statm(proc / "statm");
    std::size_t pages = 0;
    statm >> pages >> pages;
    s.rss_kb = pages * static_cast<std::size_t>(::sysconf(_SC_PAGESIZE)) / 1024;
    std::error_code ec;
    for (const auto& fd : std::filesystem::directory_iterator(proc / "fd", ec)) {
        s.fds += fd.path().empty() ? 0U : 1U;
    }
    return s;
}

// Follows a running lol until it ends or the model was asked for step `until`; its samples.
std::vector<Sample> follow(Child& lol, const Days& days, int until, std::chrono::minutes limit) {
    std::vector<Sample> samples;
    const auto give_up = std::chrono::steady_clock::now() + limit;
    while (days.reached() < until && std::chrono::steady_clock::now() < give_up) {
        if (lol.wait_for_output(R"("t":"done")", 50ms)) {
            break;
        }
        if (const auto s = sample(lol.pid(), days.reached()); s.rss_kb > 0) {
            samples.push_back(s);
        }
    }
    return samples;
}

// The most of `what` in the samples between two steps.
std::size_t peak(const std::vector<Sample>& samples, std::size_t Sample::* what, int from, int to) {
    std::size_t most = 0;
    for (const auto& s : samples) {
        if (s.step >= from && s.step < to) {
            most = std::max(most, s.*what);
        }
    }
    return most;
}

using lol::test::sanitized;

} // namespace

TEST_CASE("e2e: a run of days survives outages, cuts, limits and a kill", "[e2e][slow][soak]") {
    const int steps = steps_from_env();
    const int half = steps / 2;
    // Two phases of 2 minutes stay under ctest's 300 s, so a slow run fails with its own output;
    // bin/soak runs the binary itself, without that cap.
    const auto limit = std::chrono::minutes{2 + (std::max(0, steps - 300) / 60)};
    Days days{steps};
    auto provider = FakeProvider::start([&days](const HttpRequest& q) { return days.answer(q); });
    REQUIRE(provider.has_value());
    (*provider)->forget_requests();
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    LolWorld world{(*provider)->base_url()};
    world.set(std::format("LOL_TEST_CLOCK_SPEED={}", kSpeed));
    const auto gh_log = with_fake_gh(world);
    const auto log = repo->root() / "log.txt";
    const auto db = world.home() / ".lol" / "lol.db";

    std::string first_out; // the --json of the lol that is killed
    {
        days.lol_starts();
        auto lol = world.start(repo->root(),
                               {"-p", "--json", std::format("/feature {}", kGoal)},
                               /*pty=*/false);
        REQUIRE(lol.has_value());
        (void)follow(*lol, days, half, limit);
        INFO(lol->out().substr(lol->out().size() - std::min<std::size_t>(2000, lol->out().size())));
        INFO(lol->err());
        REQUIRE(days.reached() >= half);
        lol->signal(SIGKILL);
        first_out = lol->out();
        REQUIRE(lol->wait(10s).has_value());
    }
    const auto killed_at = days.reached();

    days.lol_starts();
    auto lol = world.start(repo->root(), {"-c", "-p", "--json", "go on"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    const auto samples = follow(*lol, days, steps + 100, limit);
    const auto exit = lol->wait(30s);
    INFO(lol->out().substr(lol->out().size() - std::min<std::size_t>(3000, lol->out().size())));
    INFO(lol->err().substr(lol->err().size() - std::min<std::size_t>(2000, lol->err().size())));
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);

    // Every step ran, once. Only the one in flight at the kill may have run again.
    std::map<int, int> ran;
    {
        std::ifstream in(log);
        for (int step = 0; in >> step;) {
            ++ran[step];
        }
    }
    int again = 0; // steps that ran twice: the kill can catch one in flight, no more
    for (int step = 1; step <= steps; ++step) {
        if (days.logs(step)) {
            INFO("step " << step << ", killed at " << killed_at);
            CHECK(ran[step] >= 1);
            CHECK(ran[step] <= (step >= killed_at - 1 && step <= killed_at ? 2 : 1));
            again += ran[step] > 1 ? 1 : 0;
        }
    }
    CHECK(again <= 1);
    const auto seen = days.seen();
    CHECK(seen.judged_goal);
    CHECK(seen.forgotten == 0);
    CHECK(seen.compactions >= steps / 30);
    CHECK(seen.outages >= steps / 100);
    CHECK(seen.cuts >= steps / 50);
    CHECK(seen.limits >= 1);
    CHECK(lol->out().contains(R"({"t":"wait","provider":)"));
    CHECK(lol->out().contains(R"({"t":"restart","agent":"main"})"));
    // The usage limit parked the run: not taken for an outage, nor retried at once.
    CHECK((first_out + lol->out()).contains(R"({"t":"park","until":)"));
    CHECK(std::filesystem::exists(repo->root() / ".claude" / "worktrees" / "side"));
    CHECK(seen.hive >= steps / 17 - 2); // a task in flight at the kill runs again, or not
    std::size_t created = 0;
    std::size_t merged = 0;
    {
        std::ifstream in(gh_log);
        for (std::string line; std::getline(in, line);) {
            created += line.starts_with("pr create") ? 1U : 0U;
            merged += line.starts_with("pr merge") ? 1U : 0U;
        }
    }
    CHECK(created >= static_cast<std::size_t>(kPrs));
    CHECK(merged >= static_cast<std::size_t>(kPrs));

    // The last fifth needs no more than the second one did.
    const auto done = steps - half;
    const auto early = [&](auto what) {
        return peak(samples, what, half + (done / 5), half + (2 * done / 5));
    };
    const auto late = [&](auto what) {
        return peak(samples, what, half + (4 * done / 5), steps + 2);
    };
    const auto db_kb =
        (std::filesystem::file_size(db) + (std::filesystem::exists(db.string() + "-wal")
                                               ? std::filesystem::file_size(db.string() + "-wal")
                                               : 0)) /
        1024;
    WARN(std::format("soak: {} steps, {} compactions, {} subagent requests, {} PRs, {} outages, "
                     "{} cuts, {} limits; RSS {} → {} KiB, fds {} → {}, lol.db {} KiB",
                     steps,
                     seen.compactions,
                     seen.hive,
                     merged,
                     seen.outages,
                     seen.cuts,
                     seen.limits,
                     early(&Sample::rss_kb),
                     late(&Sample::rss_kb),
                     early(&Sample::fds),
                     late(&Sample::fds),
                     db_kb));
    REQUIRE(early(&Sample::rss_kb) > 0); // both windows have samples: an empty one proves nothing
    REQUIRE(late(&Sample::rss_kb) > 0);
    CHECK(late(&Sample::fds) <= early(&Sample::fds) + 8);
    CHECK(db_kb < std::size_t{20} * 1024);
    if (!sanitized()) {
        CHECK(late(&Sample::rss_kb) <= early(&Sample::rss_kb) + (std::size_t{16} * 1024));
    }
}
