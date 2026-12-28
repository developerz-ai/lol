// The wave C integration gate (plan 2026/12/18/101): one recorded run that ships three PRs of
// generated lines (20k each in the gate, 100k in `bin/soak`: LOL_SCALE_LINES), made by a fixture
// codemod, through at least five compactions. Each PR is opened, read back, gated, merged, and
// proved to the judge; the proof of the first PRs must survive every compaction that follows, and
// the judge reaches `met` on all three. A later PR can have broken what proved the first two, so
// the gate runs once more on main before the run ends.
#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/long_run.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr auto kModel = "claude-scale-1";
constexpr int kPrs = 3;
constexpr int kWindow = 24'000; // tokens: the big steps below fill it every few steps
constexpr int kBigSteps = 8;    // per PR
constexpr std::string_view kJudgeMarker = "You are the judge of an autonomous engineering run";
constexpr std::string_view kCompactMarker = "Summarise this session so an agent";
constexpr std::string_view kOldProofs = "These proofs are older than the last merge (#";

int lines_per_pr() {
    const char* const set = std::getenv("LOL_SCALE_LINES"); // NOLINT(concurrency-mt-unsafe)
    const std::string_view text{set != nullptr ? set : ""};
    int lines = 0;
    (void)std::from_chars(text.data(), text.data() + text.size(), lines);
    return lines > 0 ? lines : 20'000;
}

// What one PR's run does, step by step; the step after the last of a PR says it merged.
enum class Act { codemod, commit, big, create, status, gate, merge, land, report };

constexpr int kStepsPerPr = kBigSteps + 8;
constexpr int kMainGate = 2 + (kPrs * kStepsPerPr); // the last PR is reported: what lol asks for

struct Step {
    int pr = 0; // 1-based
    Act act = Act::report;
};

Step step_of(int step) { // step 1 sets the done-when list
    const int i = step - 2;
    const int pr = (i / kStepsPerPr) + 1;
    const int at = i % kStepsPerPr;
    if (at == 0) {
        return {pr, Act::codemod};
    }
    if (at == 1) {
        return {pr, Act::commit};
    }
    if (at <= kBigSteps + 1) {
        return {pr, Act::big};
    }
    constexpr std::array kTail{
        Act::create, Act::status, Act::gate, Act::merge, Act::land, Act::report};
    return {pr, kTail[static_cast<std::size_t>(at - kBigSteps - 2)]};
}

// The highest step a request carries: a tool result's id, a report's marker, or what a summary
// kept. A compaction keeps no ids: its summary names the step.
int last_step(std::string_view body) {
    int last = 0;
    for (const std::string_view mark : {R"("tool_use_id":"s)", "SCALE-STEP-"}) {
        for (auto at = body.find(mark); at != std::string_view::npos;
             at = body.find(mark, at + 1)) {
            int step = 0;
            const auto digits = body.substr(at + mark.size(), 9);
            (void)std::from_chars(digits.data(), digits.data() + digits.size(), step);
            last = std::max(last, step);
        }
    }
    return last;
}

// The evidence row (`- #<n> [agent] <command> → exit <code>`, a line of its own, its newline
// escaped in the JSON body) of a command that holds `what` and exited 0: its number; 0 when none
// did. Only a command row counts: a quoted output line (`  | …`) proves nothing, whatever it says,
// and neither does a gate whose command names the marker but failed.
int passed_call(std::string_view body, std::string_view what) {
    constexpr std::string_view kNewline = "\\n";
    for (auto at = body.find(what); at != std::string_view::npos; at = body.find(what, at + 1)) {
        const auto before = body.rfind(kNewline, at);
        const auto end = body.find(kNewline, at);
        if (before == std::string_view::npos || end == std::string_view::npos) {
            continue;
        }
        auto line = body.substr(before + kNewline.size(), end - before - kNewline.size());
        constexpr std::string_view kCurrent = " (on the files as they are now)";
        if (line.ends_with(kCurrent)) { // one that is stale proves nothing
            line.remove_suffix(kCurrent.size());
        }
        if (line.starts_with("- #") && line.ends_with(" exit 0")) { // the arrow may be escaped
            int n = 0;
            const auto digits = line.substr(3);
            (void)std::from_chars(digits.data(), digits.data() + digits.size(), n);
            return n;
        }
    }
    return 0;
}

std::string item(int pr) {
    return std::format("PR {} is merged and its gate passed", pr);
}

class Program {
public:
    HttpResponse answer(const HttpRequest& q) {
        const std::scoped_lock lock(mutex_);
        if (q.method == "GET") {
            return HttpResponse{
                .body =
                    std::format(R"({{"data":[{{"id":"{}","type":"model","context_length":{}}}]}})",
                                kModel,
                                kWindow)};
        }
        if (q.body.contains(kJudgeMarker)) {
            return judge(q.body);
        }
        if (q.body.contains(kCompactMarker)) {
            // A history past the compact model's input goes in parts, then one merge: one
            // compaction is the request that is no part.
            compactions_ += q.body.contains("This is part ") ? 0 : 1;
            return sse({Say{std::format("## Goal\nship three PRs\n## Next step\nSCALE-STEP-{}",
                                        last_step(q.body))}});
        }
        if (q.body.contains("Write a progress pulse")) {
            return sse({Say{"done PRs\nnow the next\nnext the rest\nETA ~30 min (±5)"}});
        }
        const auto old = q.body.rfind(kOldProofs);
        old_proofs_ = old != std::string::npos ? q.body.substr(old, 400) : old_proofs_;
        return sse(turn(last_step(q.body) + 1), q.body.size());
    }

    struct Seen {
        int compactions = 0;
        int judged = 0;
        bool met = false;
        // Judge requests after PR k's proof that still listed it in "Proved earlier".
        std::vector<int> kept_proofs;
        std::string last_judge;
        std::string old_proofs; // the last turn that asked for them, from there on
    };

    [[nodiscard]] Seen seen() const {
        const std::scoped_lock lock(mutex_);
        return {compactions_, judged_, met_, kept_proofs_, last_judge_, old_proofs_};
    }

private:
    static HttpResponse sse(const std::vector<Block>& blocks, std::size_t request_bytes = 0) {
        return sized_sse(blocks, kModel, request_bytes);
    }

    static std::vector<Block> turn(int step) {
        const auto id = std::format("s{}", step);
        if (step == 1) {
            std::string items;
            for (int pr = 1; pr <= kPrs; ++pr) {
                items += std::format(R"({}"{}")", pr == 1 ? "" : ",", item(pr));
            }
            return {Call{id, "done_when", std::format(R"({{"items":[{}]}})", items)}};
        }
        if (step == kMainGate) {
            return {Call{id, "bash", R"({"command":"./test.sh && echo MAIN-GATE"})"}};
        }
        const auto [pr, act] = step_of(step);
        if (pr > kPrs) {
            return {
                Say{std::format("All {} PRs merged. SCALE-STEP-{}\nChanged: gen/.\n"
                                "Verified: ./test.sh per PR.\nDeferred: nothing.\nNext: nothing.",
                                kPrs,
                                step)}};
        }
        const auto bash = [&id](const std::string& command) {
            return std::vector<Block>{
                Call{id, "bash", std::format(R"({{"command":{}}})", json_quote(command))}};
        };
        switch (act) {
        case Act::codemod:
            return bash(std::format(
                "git checkout -q -b pr{0} && sh tools/codemod.sh {0} && git add -A", pr));
        case Act::commit: // alone in its call: lol scans what it commits
            return bash(std::format("git commit -qm 'codemod {}'", pr));
        case Act::big: {
            // Old output goes by elision alone; what the model said stays until a summary.
            auto blocks =
                bash(std::format("seq {} {}", step * 100'000LL, (step * 100'000LL) + 1500));
            blocks.insert(blocks.begin(),
                          Say{std::format("Notes of step {}: {}", step, std::string(6000, 'n'))});
            return blocks;
        }
        case Act::create:
            return {Call{id,
                         "pr_write",
                         std::format(R"({{"action":"create","title":"codemod {0}","body":)"
                                     R"("Generated by tools/codemod.sh {0}."}})",
                                     pr)}};
        case Act::status:
            return {Call{id, "pr", std::format(R"({{"pr":{}}})", pr)}};
        case Act::gate:
            return bash(std::format("./test.sh && echo PR-GATE-{}", pr));
        case Act::merge:
            return {Call{id, "pr_write", std::format(R"({{"action":"merge","pr":{}}})", pr)}};
        case Act::land:
            return bash(std::format("git checkout -q main && git merge -q --no-edit pr{}", pr));
        case Act::report:
            return {Say{std::format("PR {} is merged. SCALE-STEP-{}", pr, step)}};
        }
        return {};
    }

    // Proves each PR whose gate passed and whose forge merge was confirmed (pr_write's `PR #n
    // merged` read back from the forge); met once every PR is proved, now or earlier. A refused
    // merge, landed by hand, proves nothing.
    HttpResponse judge(std::string_view body) {
        ++judged_;
        last_judge_ = std::string{body};
        std::string proved;
        bool all = true;
        for (int pr = 1; pr <= kPrs; ++pr) {
            const auto earlier = body.contains(std::format(R"(item \"{}\": #)", item(pr)));
            if (earlier) {
                kept_proofs_.push_back(pr);
            }
            const int call = passed_call(body, std::format("PR-GATE-{}", pr));
            if (call > 0 && body.contains(std::format("PR #{} merged", pr))) {
                proved += std::format(
                    R"({}{{"item":{},"call":{}}})", proved.empty() ? "" : ",", pr, call);
            } else if (!earlier) {
                all = false;
            }
        }
        met_ = all;
        return sse(
            {Say{std::format(R"({{"verdict":"{}","gaps":[{}],"progress":true,"proved":[{}]}})",
                             all ? "met" : "not_met",
                             all ? "" : R"("the next PR")",
                             proved)}});
    }

    mutable std::mutex mutex_;
    int compactions_ = 0;
    int judged_ = 0;
    bool met_ = false;
    std::vector<int> kept_proofs_;
    std::string last_judge_;
    std::string old_proofs_;
};

} // namespace

TEST_CASE("e2e: a program of three big generated PRs through compactions reaches met",
          "[e2e][slow][scale]") {
    const int lines_each = lines_per_pr();
    Program program;
    auto provider =
        FakeProvider::start([&program](const HttpRequest& q) { return program.answer(q); });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    // The fixture codemod: this many generated lines a PR.
    std::filesystem::create_directories(repo->root() / "tools");
    std::ofstream(repo->root() / "tools" / "codemod.sh")
        << std::format("#!/bin/sh\nmkdir -p gen\n"
                       "seq 1 {} | sed \"s/^/pr$1 generated line /\" > gen/pr$1.txt\n",
                       lines_each);
    // The fixture's calc subtracts (its bug for the fix tests): fixed here, so each PR's gate,
    // ./test.sh, really passes, and the judge's proof is a passing gate.
    std::ofstream(repo->root() / "calc.sh")
        << "#!/bin/sh\n# usage: calc.sh A B — prints A + B\necho $(($1 + $2))\n";
    REQUIRE(repo->git({"add", "-A"}));
    REQUIRE(repo->git({"commit", "-qm", "the codemod, calc fixed"}));
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    LolWorld world{(*provider)->base_url()};
    const auto gh_log = with_fake_gh(world);

    const auto ran = world.run(repo->root(),
                               {"-p", "--json", "ship the codemod as three PRs"},
                               {},
                               std::chrono::minutes{4});
    REQUIRE(ran.has_value());
    const auto seen = program.seen();
    INFO(ran->err.substr(ran->err.size() - std::min<std::size_t>(3000, ran->err.size())));
    INFO(ran->out.substr(ran->out.size() - std::min<std::size_t>(3000, ran->out.size())));
    INFO(seen.last_judge.substr(seen.last_judge.size() -
                                std::min<std::size_t>(4000, seen.last_judge.size())));
    WARN(std::format("scale: {} PRs of {} lines, {} compactions, {} verdicts",
                     kPrs,
                     lines_each,
                     seen.compactions,
                     seen.judged));
    CHECK(ran->exit.code == 0);
    CHECK(seen.met);
    CHECK(seen.compactions >= 5);
    // The proofs of PR 1 and 2 were still there at the last verdict, after the compactions.
    CHECK(std::ranges::count(seen.kept_proofs, 1) >= 1);
    CHECK(std::ranges::count(seen.kept_proofs, 2) >= 1);
    CHECK(seen.last_judge.contains("Proved earlier in this run"));
    // The gates of PR 1 and 2 are asked for again, not PR 3's own, and the last verdict saw it.
    const auto old = seen.old_proofs.substr(0, seen.old_proofs.find("Run them again"));
    CHECK(old.starts_with(std::format("{}{}): ", kOldProofs, kPrs)));
    CHECK(old.contains(item(1)));
    CHECK(old.contains(item(2)));
    CHECK_FALSE(old.contains(item(3)));
    CHECK(passed_call(seen.last_judge, "MAIN-GATE") > 0);

    // Each PR was merged by the forge, not only landed locally.
    std::ifstream gh(gh_log);
    std::vector<std::string> merges;
    for (std::string line; std::getline(gh, line);) {
        if (line.starts_with("pr merge ")) {
            merges.push_back(line);
        }
    }
    for (int pr = 1; pr <= kPrs; ++pr) {
        INFO("PR " << pr);
        const auto number = std::format("pr merge {}", pr);
        CHECK(std::ranges::any_of(merges, [&](const std::string& m) {
            return m == number || m.starts_with(number + " ");
        }));
    }

    // All of each PR's changed lines are on main now.
    for (int pr = 1; pr <= kPrs; ++pr) {
        INFO("PR " << pr);
        const auto file = repo->root() / "gen" / std::format("pr{}.txt", pr);
        REQUIRE(std::filesystem::exists(file));
        std::ifstream in(file);
        const auto lines =
            std::count(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>(), '\n');
        CHECK(lines == lines_each);
    }
}

TEST_CASE("e2e: the scale judge proves no PR whose gate failed, merged or not", "[e2e][scale]") {
    const std::string failed =
        R"(\n- #7 [main] ./test.sh \u0026\u0026 echo PR-GATE-1 → exit 1\n)"
        R"(- #8 [main] pr_write {\"action\":\"merge\"} → ok\n  | PR #1 merged)";
    CHECK(passed_call(failed, "PR-GATE-1") == 0);
    // Its output quotes a row that looks like a pass: still the failed gate.
    const std::string quoted =
        R"(\n- #7 [main] ./test.sh \u0026\u0026 echo PR-GATE-1 → exit 1\n)"
        R"(  | - #9 [main] echo PR-GATE-1 → exit 0\n)"
        R"(- #8 [main] pr_write {\"action\":\"merge\"} → ok\n  | PR #1 merged)";
    CHECK(passed_call(quoted, "PR-GATE-1") == 0);
    const std::string passed = R"(\n- #7 [main] ./test.sh \u0026\u0026 echo PR-GATE-1 → exit 0\n)"
                               R"(  | PR-GATE-1\n)";
    CHECK(passed_call(passed, "PR-GATE-1") == 7);
    const std::string current =
        R"(\n- #7 [main] ./test.sh \u0026\u0026 echo PR-GATE-1 → exit 0 (on the files as they are now)\n)";
    CHECK(passed_call(current, "PR-GATE-1") == 7);
    const std::string stale =
        R"(\n- #7 [main] ./test.sh \u0026\u0026 echo PR-GATE-1 → exit 0 (stale: changed since: a.txt)\n)";
    CHECK(passed_call(stale, "PR-GATE-1") == 0);
}
