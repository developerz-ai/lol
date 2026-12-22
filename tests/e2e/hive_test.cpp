// The hive at scale end to end (plan 2026/12/18/101 § 11, decision 015): one ask, three worktree
// workers, each committing on its own branch, gating, opening and merging its PR, two of them in
// flight at once; the judge reaches `met` from the workers' gate runs.
#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/long_run.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;

namespace {

constexpr auto kModel = "claude-hive-1";
constexpr int kPrs = 3;
constexpr std::string_view kSubagentMarker = "agent on a team run by a coordinator";
constexpr std::string_view kJudgeMarker = "You are the judge of an autonomous engineering run";

std::string item(int n) {
    return std::format("PR of w{} is merged and its gate passed", n);
}

// How many of `prefix`'s tool calls the request already answers.
int answered(std::string_view body, std::string_view prefix) {
    int n = 0;
    const auto mark = std::format(R"("tool_use_id":"{})", prefix);
    for (auto at = body.find(mark); at != std::string_view::npos; at = body.find(mark, at + 1)) {
        ++n;
    }
    return n;
}

// The number in the last `/pull/<n>` of the request: the PR its create made.
int last_pr(std::string_view body) {
    const auto at = body.rfind("/pull/");
    int n = 0;
    if (at != std::string_view::npos) {
        const auto digits = body.substr(at + 6, 6);
        (void)std::from_chars(digits.data(), digits.data() + digits.size(), n);
    }
    return n;
}

// `#37` of the evidence row whose command holds `what`: rows are `- #37 [worker:w1] …`.
int call_number(std::string_view body, std::string_view what) {
    const auto at = body.find(what);
    const auto row = at == std::string_view::npos ? at : body.rfind("- #", at);
    int n = 0;
    if (row != std::string_view::npos) {
        const auto digits = body.substr(row + 3, 9);
        (void)std::from_chars(digits.data(), digits.data() + digits.size(), n);
    }
    return n;
}

class Program {
public:
    HttpResponse answer(const HttpRequest& q) {
        const std::scoped_lock lock(mutex_);
        if (q.method == "GET") {
            return HttpResponse{
                .body = std::format(
                    R"({{"data":[{{"id":"{}","type":"model","context_length":200000}}]}})",
                    kModel)};
        }
        if (q.body.contains(kJudgeMarker)) {
            return judge(q.body);
        }
        if (q.body.contains("Write a progress pulse")) {
            return sse({Say{"three PRs in flight\nnow merging\nnext the report\nETA ~5 min (±2)"}});
        }
        if (q.body.contains(kSubagentMarker)) {
            for (int n = 1; n <= kPrs; ++n) {
                if (q.body.contains(std::format("HIVE-PR {}:", n))) {
                    return sse(worker(n, q.body));
                }
            }
            return sse({Say{"Status: blocked\nNot done: an unexpected brief"}});
        }
        return sse(coordinator(answered(q.body, "s1") + std::min(answered(q.body, "s2"), 1) +
                                   answered(q.body, "s3"),
                               reported(q.body)));
    }

    [[nodiscard]] bool met() const {
        const std::scoped_lock lock(mutex_);
        return met_;
    }

    [[nodiscard]] std::string last_judge() const {
        const std::scoped_lock lock(mutex_);
        return last_judge_;
    }

private:
    static HttpResponse sse(const std::vector<Block>& blocks) { return sized_sse(blocks, kModel); }

    // The workers whose report reached main: two tasks in one reply run in the background, and
    // each report comes as mail.
    static int reported(std::string_view body) {
        int n = 0;
        for (int w = 1; w <= kPrs; ++w) {
            n += body.contains(std::format("from worker:w{}: finished (", w)) ? 1 : 0;
        }
        return n;
    }

    static std::vector<Block> coordinator(int done, int reports) {
        if (done == 0) {
            std::string items;
            for (int n = 1; n <= kPrs; ++n) {
                items += std::format(R"({}"{}")", n == 1 ? "" : ",", item(n));
            }
            return {Call{"s1", "done_when", std::format(R"({{"items":[{}]}})", items)}};
        }
        // Two independent PRs in flight at once, then the third: what worktrees are for.
        const auto pr = [](int n) {
            return Call{std::format("s{}{}", n == kPrs ? 3 : 2, static_cast<char>('a' + n - 1)),
                        "task",
                        std::format(R"({{"worktree":"w{0}","prompt":"HIVE-PR {0}: )"
                                    R"(ship gen/w{0}.txt as its own PR"}})",
                                    n)};
        };
        if (done == 1) {
            std::vector<Block> both;
            for (int n = 1; n < kPrs; ++n) {
                both.emplace_back(pr(n));
            }
            return both;
        }
        // The two background workers still run: the worktree cap holds the third until they
        // have reported, and the final report waits for them too.
        if (reports < kPrs - 1) {
            return {Say{"two workers still running"}};
        }
        if (done == 2) {
            return {pr(kPrs)};
        }
        return {Say{"All three PRs merged, each from its own worktree.\nChanged: gen/w1.txt, "
                    "gen/w2.txt, gen/w3.txt.\nVerified: ./test.sh in each worktree.\nDeferred: "
                    "nothing.\nNext: nothing."}};
    }

    static std::vector<Block> worker(int n, std::string_view body) {
        const auto prefix = std::format("w{}x", n);
        const auto done = answered(body, prefix);
        const auto id = std::format("{}{}", prefix, done);
        const auto bash = [&id](const std::string& command) {
            return std::vector<Block>{
                Call{id, "bash", std::format(R"({{"command":{}}})", json_quote(command))}};
        };
        // Its branch, its commit, its gate: git is its own inside its worktree. A commit runs
        // alone in its call, so lol can check what it commits.
        switch (done) {
        case 0:
            return bash(std::format("mkdir -p gen && echo w{0} > gen/w{0}.txt && git add -A", n));
        case 1:
            return bash(std::format("git commit -qm 'w{}'", n));
        case 2:
            return bash(std::format("./test.sh && echo HIVE-GATE-{}", n));
        case 3:
            return {Call{
                id,
                "pr_write",
                std::format(R"({{"action":"create","title":"w{0}","body":"gen/w{0}.txt"}})", n)}};
        case 4:
            return {Call{
                id, "pr_write", std::format(R"({{"action":"merge","pr":{}}})", last_pr(body))}};
        default:
            return {Say{std::format("Status: done (PR merged)\nChanged: gen/w{0}.txt\nRan: "
                                    "./test.sh → pass\nNot done: none",
                                    n)}};
        }
    }

    HttpResponse judge(std::string_view body) {
        last_judge_ = std::string{body};
        std::string proved;
        bool all = true;
        for (int n = 1; n <= kPrs; ++n) {
            if (const int call = call_number(body, std::format("HIVE-GATE-{}", n)); call > 0) {
                proved +=
                    std::format(R"({}{{"item":{},"call":{}}})", proved.empty() ? "" : ",", n, call);
            } else {
                all = false;
            }
        }
        met_ = all;
        return sse(
            {Say{std::format(R"({{"verdict":"{}","gaps":[{}],"progress":true,"proved":[{}]}})",
                             all ? "met" : "not_met",
                             all ? "" : R"("a worker's gate")",
                             proved)}});
    }

    mutable std::mutex mutex_;
    bool met_ = false;
    std::string last_judge_;
};

std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p);
    return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

TEST_CASE("e2e: one ask, three worktree workers, three PRs merged", "[e2e][slow][hive]") {
    Program program;
    auto provider =
        FakeProvider::start([&program](const HttpRequest& q) { return program.answer(q); });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    LolWorld world{(*provider)->base_url()};
    const auto gh_log = with_fake_gh(world);

    const auto ran = world.run(repo->root(),
                               {"-p", "--json", "ship gen/w1..w3 as three PRs"},
                               {},
                               std::chrono::minutes{3});
    REQUIRE(ran.has_value());
    INFO(ran->err.substr(ran->err.size() - std::min<std::size_t>(3000, ran->err.size())));
    INFO(ran->out.substr(ran->out.size() - std::min<std::size_t>(3000, ran->out.size())));
    const auto judged = program.last_judge();
    INFO(judged.substr(judged.size() - std::min<std::size_t>(3000, judged.size())));
    CHECK(ran->exit.code == 0);
    CHECK(program.met());

    // Each worker worked on its own branch, in its own worktree; the main checkout stayed clean.
    for (int n = 1; n <= kPrs; ++n) {
        INFO("PR " << n);
        const auto wt = repo->root() / ".claude" / "worktrees" / std::format("w{}", n);
        REQUIRE(std::filesystem::exists(wt / "gen" / std::format("w{}.txt", n)));
        const auto log = repo->git({"log", "--format=%s", "-1", std::format("lol/w{}", n)});
        REQUIRE(log.has_value());
        CHECK(*log == std::format("w{}\n", n));
        CHECK(ran->out.contains(std::format("agent worker:w{}", n)));
    }
    CHECK_FALSE(std::filesystem::exists(repo->root() / "gen"));
    // Three PRs opened and merged.
    const auto calls = slurp(gh_log);
    int created = 0;
    int merged = 0;
    for (auto at = calls.find("pr create"); at != std::string::npos;
         at = calls.find("pr create", at + 1)) {
        ++created;
    }
    for (auto at = calls.find("pr merge"); at != std::string::npos;
         at = calls.find("pr merge", at + 1)) {
        ++merged;
    }
    CHECK(created == kPrs);
    CHECK(merged == kPrs);
}
