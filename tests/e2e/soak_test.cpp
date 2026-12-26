// A run of days in minutes: the real binary, a clock that goes 2000 times faster, hundreds of
// steps, dozens of compactions, subagents (task calls), ten PRs opened and merged, outages, cut
// replies, a usage limit, and one kill -9 in the middle. The gate runs 90 steps, enough for each of
// these to happen; `bin/soak` runs the long version (LOL_SOAK_STEPS).
#include "../support/platform.hpp" // shared with the unit tests
#include "../support/sanitized.hpp"
#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/long_run.hpp"
#include "support/procs.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"
#include "support/temp_dir.hpp"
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
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr auto kModel = "claude-soak-1";
constexpr int kSpeed = 2000;
// Tokens: compacts every few steps. At 50k what a summary leaves, pins and all, is just past the
// share of the threshold (kAfterCompactPercent) over which tool output goes too: few summaries
// follow then.
constexpr int kWindow = 56'000;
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
    return steps > 0 ? steps : 90;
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
    // One fault every so many calls; closer together in a run too short to reach them all.
    [[nodiscard]] int every(int calls) const {
        constexpr int kEnough = 300; // steps
        return std::max(2, calls * std::min(steps_, kEnough) / kEnough);
    }

    std::optional<HttpResponse> fault(const HttpRequest& q) {
        if (down_ > 0) {
            --down_;
            return error(503, "api_error", "busy");
        }
        ++calls_;
        if (calls_ % every(211) == 0) {
            ++limits_;
            const auto real = std::chrono::system_clock::now();
            const auto lol_now = lol_started_ + ((real - lol_started_) * kSpeed);
            return error(429,
                         "rate_limit_error",
                         std::format("session limit reached, resets at {:%FT%TZ}",
                                     std::chrono::floor<std::chrono::seconds>(lol_now + 1h)));
        }
        if (calls_ % every(67) == 0) { // past the quick tries, so it is an outage
            ++outages_;
            down_ = 11;
            return error(529, "overloaded_error", "overloaded");
        }
        if (calls_ % every(31) == 0 && !q.body.contains("You are the judge")) {
            ++cuts_;
            auto reply = sse({Say{"A reply that is cut off in the middle"}});
            reply.reset_after = reply.body.find("content_block_stop");
            return reply;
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
    return {.step = step,
            .rss_kb = lol::test::resident_kb(pid),
            .fds = lol::test::open_descriptors(pid)};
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
    CHECK(seen.outages >= std::max(1, steps / 100));
    CHECK(seen.cuts >= std::max(1, steps / 50));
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

namespace {

// 02-core § Done when: one ask in the REPL, three lines typed while it runs (an addition, a ban,
// a scope cut), two compactions after them, four background workers of which one meets an
// outage of its provider. The run ends `met`, the three lines honoured, nothing left behind.
constexpr std::string_view kAsk = "LONG-ASK: four workers each write out/w<n>.txt";
constexpr std::string_view kAdd = "also write out/extra.txt";
constexpr std::string_view kBan = "never touch calc.sh";
constexpr std::string_view kCut = "skip out/summary.txt, the four files are enough";
constexpr int kWorkers = 4;
constexpr int kFillers = 12; // big outputs after the lines: the window fills, twice at least
constexpr int kOutage = 6;   // the fourth worker's first requests: past the quick tries

class Program {
public:
    explicit Program(std::filesystem::path gate_dir) : typing_(std::move(gate_dir), "typing") {}

    void root(std::filesystem::path repo) {
        const std::scoped_lock lock(mutex_);
        repo_ = std::move(repo);
    }

    [[nodiscard]] const Gate& typing() const { return typing_; }

    HttpResponse answer(const HttpRequest& q) {
        const std::scoped_lock lock(mutex_);
        if (q.method == "GET") {
            return HttpResponse{
                .body =
                    std::format(R"({{"data":[{{"id":"{}","type":"model","context_length":{}}}]}})",
                                kModel,
                                kWindow)};
        }
        const std::string_view body = q.body;
        if (body.contains("You are the judge of an autonomous engineering run")) {
            return judge(body);
        }
        if (body.contains("Summarise this session so an agent")) {
            // Each summary names its compaction: main's next request carries the number only
            // when the compaction was main's own (a worker's goes back to that worker).
            compactions_ += body.contains("This is part ") ? 0 : 1;
            return sse({Say{
                std::format("## Goal\nfour workers write out/ (summary {})\n## Next step\ngo on",
                            compactions_)}});
        }
        if (body.contains("Write a progress pulse")) {
            return sse({Say{"done some\nnow more\nnext the rest\nETA ~5 min (±5)"}});
        }
        if (body.contains(kSubagentMarker)) {
            return worker(body);
        }
        return sse(main_turn(body), q.body.size());
    }

    struct Seen {
        int compactions = 0;
        int compactions_after_lines = 0;
        int outage = 0;
        bool judged_lines = false;
        int main_steps = 0;
    };

    [[nodiscard]] Seen seen() const {
        const std::scoped_lock lock(mutex_);
        return {compactions_, compactions_after_lines(), outage_, judged_lines_, reached_};
    }

private:
    // Main's compactions after its first request that carried the three lines: the summaries
    // main was shown that were written after that request.
    [[nodiscard]] int compactions_after_lines() const {
        return static_cast<int>(main_summaries_.size());
    }

    HttpResponse judge(std::string_view body) {
        const bool lines = body.contains(kAdd) && body.contains(kBan) && body.contains(kCut);
        judged_lines_ = judged_lines_ || lines;
        int written = 0;
        for (int n = 1; n <= kWorkers; ++n) {
            written += std::filesystem::exists(repo_ / "out" / std::format("w{}.txt", n)) ? 1 : 0;
        }
        if (written < kWorkers) {
            return sse({Say{R"({"verdict":"not_met","gaps":["a worker's file"],"progress":true,)"
                            R"("wait":true})"}});
        }
        return sse(
            {Say{lines ? R"({"verdict":"met","gaps":[],"progress":true})"
                       : R"({"verdict":"not_met","gaps":["the user's lines"],"progress":true})"}});
    }

    HttpResponse worker(std::string_view body) {
        for (int n = 1; n <= kWorkers; ++n) {
            if (!body.contains(std::format("LONG-W{}:", n))) {
                continue;
            }
            if (n == kWorkers && outage_ < kOutage) {
                ++outage_;
                return HttpResponse{.status = 529,
                                    .body = R"({"type":"error","error":{"type":"overloaded_error",)"
                                            R"("message":"overloaded"}})"};
            }
            const auto id = std::format("w{}-{}", n, assistant_turns(body));
            if (assistant_turns(body) == 0) {
                return sse(
                    {Call{id,
                          "bash",
                          std::format(R"({{"command":"mkdir -p out && echo w{0} > out/w{0}.txt"}})",
                                      n)}});
            }
            return sse({Say{std::format("Status: done\nChanged: out/w{}.txt\nRan: echo → ok\n"
                                        "Not done: none",
                                        n)}});
        }
        return sse({Say{"Status: done\nChanged: nothing\nNot done: none"}});
    }

    std::vector<Block> main_turn(std::string_view body) {
        const int step = last_step(body) + 1;
        reached_ = std::max(reached_, step);
        const auto id = std::format("s{}", step);
        const bool lines = body.contains(kAdd) && body.contains(kBan) && body.contains(kCut);
        if (lines && compactions_at_lines_ < 0) {
            compactions_at_lines_ = compactions_;
        }
        for (int n = compactions_at_lines_ + 1; compactions_at_lines_ >= 0 && n <= compactions_;
             ++n) {
            if (body.contains(std::format("(summary {})", n))) {
                main_summaries_.insert(n);
            }
        }
        constexpr int kTyped = 3;
        constexpr int kAfter = kTyped + kFillers;
        if (step == 1) {
            return {Call{id,
                         "done_when",
                         R"({"items":["out/w1.txt … out/w4.txt are written by four workers"]})"}};
        }
        if (step == 2) {
            std::vector<Block> tasks;
            for (int n = 1; n <= kWorkers; ++n) {
                tasks.emplace_back(Call{
                    std::format("{}-{}", id, n),
                    "task",
                    std::format(R"({{"role":"worker","prompt":"LONG-W{0}: write out/w{0}.txt",)"
                                R"("background":true}})",
                                n)});
            }
            return tasks;
        }
        if (step == kTyped) {
            return {Call{id, "bash", typing_.bash()}};
        }
        if (step <= kAfter) { // long outputs, of lines as wide as a log's: the window fills
            return {
                Call{id,
                     "bash",
                     std::format(R"({{"command":"seq -f 'line %.0f of the long log of a build' )"
                                 R"({} {}"}})",
                                 step * 100'000LL,
                                 (step * 100'000LL) + 1000)}};
        }
        // What the three lines changed, read from what the model is shown at this point: after
        // two compactions, so they must have survived them.
        if (step == kAfter + 1) {
            return {Call{id,
                         "bash",
                         body.contains(kAdd) ? R"({"command":"echo extra > out/extra.txt"})"
                                             : R"({"command":"true"})"}};
        }
        if (step == kAfter + 2) {
            return {Call{id,
                         "bash",
                         body.contains(kBan) ? R"({"command":"true"})"
                                             : R"({"command":"echo '# touched' >> calc.sh"})"}};
        }
        if (step == kAfter + 3) {
            return {Call{id,
                         "bash",
                         body.contains(kCut) ? R"({"command":"true"})"
                                             : R"({"command":"echo all > out/summary.txt"})"}};
        }
        return {Say{"Four workers wrote out/.\nChanged: out/.\nVerified: the files are there.\n"
                    "Deferred: nothing.\nNext: nothing."}};
    }

    mutable std::mutex mutex_;
    Gate typing_;
    std::filesystem::path repo_;
    int compactions_ = 0;
    int compactions_at_lines_ = -1;
    std::set<int> main_summaries_; // numbers of the summaries main was shown after the lines
    int outage_ = 0;
    int reached_ = 0;
    bool judged_lines_ = false;
};

} // namespace

TEST_CASE("e2e: one ask, three typed lines, two compactions, four workers, an outage → met",
          "[e2e][slow]") {
    SubreaperScope reaper;
    TempDir gates{"gates"};
    Program program{gates.path()};
    Repl repl{[&program](const HttpRequest& q) { return program.answer(q); }};
    program.root(repl.root());
    repl.world().set(std::format("LOL_TEST_CLOCK_SPEED={}", kSpeed)); // the outage's backoff
    repl.start({"-m", kModel});
    repl.type(std::format("/goal {}", kAsk));
    REQUIRE(repl.reaches(program.typing()));
    repl.type(kAdd);
    repl.type(kBan);
    repl.type(kCut);
    program.typing().open();
    const bool done = repl.done();
    const auto seen = program.seen();
    INFO(repl.since().substr(repl.since().size() -
                             std::min<std::size_t>(3000, repl.since().size())));
    INFO("compactions " << seen.compactions << " (after the lines " << seen.compactions_after_lines
                        << "), outage answers " << seen.outage << ", main steps "
                        << seen.main_steps);
    CHECK(done);
    CHECK(seen.judged_lines);
    CHECK(seen.compactions_after_lines >= 2);
    CHECK(seen.outage == kOutage);
    for (int n = 1; n <= kWorkers; ++n) {
        CHECK(std::filesystem::exists(repl.root() / "out" / std::format("w{}.txt", n)));
    }
    CHECK(std::filesystem::exists(repl.root() / "out" / "extra.txt"));         // the addition
    CHECK(repl.repo().git({"diff", "--quiet", "--", "calc.sh"}).has_value());  // the ban
    CHECK_FALSE(std::filesystem::exists(repl.root() / "out" / "summary.txt")); // the scope cut

    REQUIRE(repl.quit());
    reaper.reap_orphans(0);
    // Nothing left: no process of the run, no lock, no worktree.
    CHECK(descendants_of(::getpid()).empty());
    std::error_code ec;
    for (const auto& dir : {repl.root() / "tmp" / "lol", repl.world().home() / ".lol" / "locks"}) {
        for (const auto& e : std::filesystem::recursive_directory_iterator(dir, ec)) {
            INFO(e.path().string());
            CHECK(e.path().extension() != ".lock");
        }
    }
    CHECK_FALSE(std::filesystem::exists(repl.root() / ".claude" / "worktrees"));
}
