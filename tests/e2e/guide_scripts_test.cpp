// The scripts of docs/guide/recipes.md, taken from the page and run: what a user copies works.
#include "lol/store/session_lock.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef LOL_E2E_FIXTURES
#error "LOL_E2E_FIXTURES must name tests/e2e/fixtures (set by CMake)"
#endif

using namespace lol::e2e;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

constexpr const char* kModel = "claude-e2e-1";

std::string text_of(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>{in}, {}};
}

void program(const fs::path& path, std::string_view text) {
    std::ofstream(path) << text;
    fs::permissions(path, fs::perms::owner_all);
}

// The code block of the page that is the script `name`: the line under its #! names it.
std::string script(std::string_view name) {
    constexpr std::string_view kHead = "#!/usr/bin/env ";
    const auto page = text_of(LOL_E2E_FIXTURES "/../../../docs/guide/recipes.md");
    for (auto at = page.find(kHead); at != std::string::npos; at = page.find(kHead, at + 1)) {
        const auto line = page.find('\n', at) + 1;
        if (page.substr(line, page.find('\n', line) - line).contains(name)) {
            return page.substr(at, page.find("```", at) - at);
        }
    }
    FAIL("no script " << name << " in docs/guide/recipes.md");
    return {};
}

// A project with two issues labelled "lol", 7 and 9, and a model that does what it is asked but
// for issue 9, which only a person can settle. The page's scripts are on PATH, beside a gh that
// writes down what it is told.
struct Desk {
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    // `argv[0]`: a script of the page, by its path, as this test's own PATH has none of them.
    [[nodiscard]] Captured run(std::vector<std::string> argv) const {
        argv.front() = (world.home() / "bin" / argv.front()).string();
        auto ran = run_capture(std::move(argv), repo.root(), world.env());
        REQUIRE(ran.has_value());
        return *ran;
    }

    [[nodiscard]] std::string home(std::string_view file) const {
        return text_of(world.home() / file);
    }
};

Desk desk(std::vector<ScriptedModel::Turn> turns = {{Say{report("BUILT")}}}) {
    ScriptedModel works{kModel};
    works.main(std::move(turns));
    works.judge({ScriptedModel::met()}).priced(10);
    ScriptedModel asks{kModel};
    asks.main(
        {{Call{"t0", "ask", R"({"questions":[{"q":"Which host?","options":["Pages","S3"]}]})"}}});
    asks.priced(10);
    auto provider = FakeProvider::start(
        [works = works.responder(), asks = asks.responder()](const HttpRequest& request) {
            return request.body.contains("issue #9") ? asks(request) : works(request);
        });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    Desk d{.provider = std::move(*provider), .repo = std::move(*repo), .world = LolWorld{url}};
    const auto bin = d.world.home() / "bin";
    fs::create_directories(bin);
    fs::create_symlink(lol_binary(), bin / "lol");
    for (const auto* name : {"nightly.sh", "until-done.sh", "issues.sh", "cost.py"}) {
        program(bin / name, script(name));
    }
    program(bin / "gh", R"(#!/bin/sh
case "$*" in
"issue list"*) printf '7\n9\n' ;;
"issue comment"*) { echo "$*"; cat; } >>"$HOME/told" ;;
"issue edit"*) echo "$*" >>"$HOME/told" ;;
*) exit 4 ;;
esac
)");
    program(bin / "sleep", "#!/bin/sh\n"); // until-done.sh waits a minute before it starts again
    d.world.path_first(bin);
    return d;
}

std::size_t times(std::string_view text, std::string_view what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != text.npos; at = text.find(what, at + what.size())) {
        ++n;
    }
    return n;
}

// until-done.sh on the run "job", started once more after its end, as each boot does.
void check_stays_over(const Desk& d, const std::vector<std::string>& argv) {
    const auto asked = d.provider->requests().size();
    const auto starts = d.home("lol-runs/job.starts");
    const auto again = d.run(argv);
    INFO(show(again));
    CHECK(again.exit.code == 0);
    CHECK(again.out + again.err == "");
    CHECK(d.provider->requests().size() == asked);
    CHECK(d.home("lol-runs/job.starts") == starts);
}

} // namespace

TEST_CASE("e2e: the guide's script for issues runs one lol each and asks on the issue", "[e2e]") {
    const auto d = desk();
    const auto ran = d.run({"issues.sh"});
    INFO(show(ran));
    CHECK(ran.exit.code == 0);
    CHECK(ran.out.contains("#7: exit 0\n"));
    CHECK(ran.out.contains("#9: exit 4\n")); // the first lol did not eat the rest of the list
    const auto told = d.home("told");
    CHECK(told.starts_with("issue comment 9 --body-file -\n"));
    CHECK(told.contains("1. Which host?"));
    CHECK(told.contains("lol -p --resume=id:"));
    CHECK(told.ends_with("issue edit 9 --remove-label lol\n"));

    const auto bill = d.run({"cost.py",
                             (d.world.home() / "lol-runs/issue-7.jsonl").string(),
                             (d.world.home() / "lol-runs/issue-9.jsonl").string()});
    INFO(show(bill));
    CHECK(bill.exit.code == 0);
    // 120 tokens in and 42 out at $10 a million, each call (support/anthropic_sse.cpp).
    CHECK(bill.out == "$0.0032  main     env.anthropic/claude-e2e-1\n"
                      "$0.0016  judge    env.anthropic/claude-e2e-1\n"
                      "$0.0049  total\n");
}

TEST_CASE("e2e: the guide's nightly script is silent when the run is done, and says why not",
          "[e2e]") {
    auto d = desk();
    const auto root = d.repo.root().string();
    const auto done = d.run({"nightly.sh", root, "fix a flaky test"});
    INFO(show(done));
    CHECK(done.exit.code == 0);
    CHECK(done.out + done.err == ""); // cron mails whatever it prints

    const auto asks = d.run({"nightly.sh", root, "fix issue #9"});
    INFO(show(asks));
    CHECK(asks.exit.code == 4);
    CHECK(asks.out.contains("1. Which host?"));
    CHECK(asks.out.contains("\nnext: lol -p --resume=id:"));

    d.world.set("ANTHROPIC_API_KEY=");
    const auto broken = d.run({"nightly.sh", root, "fix a flaky test"});
    INFO(show(broken));
    CHECK(broken.exit.code == 2);
    CHECK(broken.out.contains("no provider configured\nfix: "));
}

TEST_CASE("e2e: the guide's until-done.sh goes on after a kill -9 and a reboot, until it is done",
          "[e2e]") {
    // A command that ends whoever `kills` names, the first time it runs.
    const auto step = [](int n, std::string_view kills) {
        return ScriptedModel::Turn{
            Call{std::format("step-{}", n),
                 "bash",
                 std::format(R"({{"command":"mkdir killed-{0} 2>/dev/null && {{ kill -9 {1}; )"
                             R"(/bin/sleep 30; }}; echo step-{0} >> steps.log"}})",
                             n,
                             kills)}};
    };
    const auto d = desk({step(1, "$PPID"),
                         step(2, "$(ps -o ppid= -p $PPID) $PPID"), // the script too: a reboot
                         {Say{report("BUILT")}}});
    const std::vector<std::string> argv{
        "until-done.sh", d.repo.root().string(), "job", "run the two steps"};
    const auto cut = d.run(argv);
    INFO(show(cut));
    CHECK(cut.exit.signal == SIGKILL);
    CHECK(times(d.home("lol-runs/job.starts"), "\n") == 2); // it had started lol again by itself
    // After a boot no lol of before is there. Here the killed one may still be on its way out, and
    // has its session until then.
    for (int n = 0; n < 2000 && lol::store::SessionLock::held(d.world.home() / ".lol/locks", 1);
         ++n) {
        std::this_thread::sleep_for(10ms);
    }

    const auto done = d.run(argv);
    INFO(show(done) << d.home("lol-runs/job.err"));
    CHECK(done.exit.code == 0);
    CHECK(done.out.starts_with("BUILT\n"));
    const auto events = d.home("lol-runs/job.jsonl");
    CHECK(times(events, R"({"t":"session",)") == 3);
    CHECK(times(events, R"({"t":"session","id":"1",)") == 3); // one run, not three
    CHECK(d.repo.read(".claude/worktrees/job/steps.log").value_or("") == "step-1\nstep-2\n");
    check_stays_over(d, argv);
}

TEST_CASE("e2e: the guide's until-done.sh stops at a question, and at what a person must put right",
          "[e2e]") {
    auto d = desk();
    const std::vector<std::string> argv{
        "until-done.sh", d.repo.root().string(), "job", "fix issue #9"};
    d.world.set("ANTHROPIC_API_KEY=");
    const auto broken = d.run(argv);
    INFO(show(broken));
    CHECK(broken.exit.code == 2);
    CHECK(broken.out.contains("no provider configured\nfix: "));

    d.world.set("ANTHROPIC_API_KEY=e2e-not-a-real-key"); // put right, the same line goes on
    const auto asks = d.run(argv);
    INFO(show(asks));
    CHECK(asks.exit.code == 4);
    CHECK(asks.out.contains("1. Which host?"));
    CHECK(asks.out.contains("\nnext: lol -p --resume=id:"));
    CHECK(times(d.home("lol-runs/job.starts"), "\n") == 2);
    check_stays_over(d, argv);
}

TEST_CASE("e2e: the guide's until-done.sh starts lol ten times and no more", "[e2e]") {
    const auto d = desk();
    const auto lol = d.world.home() / "bin/lol";
    fs::remove(lol); // the link: what is written there would go into the lol under test
    program(lol, "#!/bin/sh\nkill -9 $$\n");
    const auto ran = d.run({"until-done.sh", d.repo.root().string(), "job", "fix a flaky test"});
    INFO(show(ran));
    CHECK(ran.exit.code == 1);
    CHECK(ran.out.starts_with("job: started 10 times and not done."));
    CHECK(times(d.home("lol-runs/job.starts"), "\n") == 10);
}
