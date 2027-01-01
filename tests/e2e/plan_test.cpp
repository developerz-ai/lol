// One run that plans and then builds compacts once in between: at the right moment, never at
// another one, and whatever happens to the summary.
#include "lol/app/session.hpp"

#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/live_session.hpp"
#include "support/lol.hpp"
#include "support/long_run.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr auto kModel = "claude-e2e-1";
constexpr auto kPlanDir = "docs/plans/2026/12/16/101-x";

struct Turn {
    std::vector<Block> blocks;
    int context = 120; // the input tokens the reply reports
};

constexpr int kBig = 60'000;

Turn bash(std::string id, std::string_view command, int context = 120) {
    return {{Call{std::move(id), "bash", std::format(R"({{"command":"{}"}})", command)}}, context};
}

Turn write(std::string id, std::string_view path) {
    return {
        {Say{"PLANNING-CHATTER"},
         Call{std::move(id), "write", std::format(R"({{"path":"{}","content":"x\n"}})", path)}}};
}

Turn plan() {
    return write("plan", std::string{kPlanDir} + "/overview.md");
}

Turn create() {
    return {
        {Call{"create", "pr_write", R"({"action":"create","title":"plan","body":"The plan."})"}}};
}

Turn merge(int context = kBig) {
    return {{Call{"merge", "pr_write", R"({"action":"merge","pr":12})"}}, context};
}

Turn done() {
    return {{Say{"done\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: "
                 "nothing."}}};
}

// The main agent's turns in order, whatever its history looks like: a compaction shortens it.
struct Script {
    std::mutex mutex;
    std::vector<Turn> turns;
    std::size_t next = 0;
    HttpResponse summary;
    std::function<void()> on_compact;
};

HttpResponse reply(const std::vector<Block>& blocks, int context = 120) {
    auto body = anthropic_sse(blocks, kModel);
    const std::string_view fixed = R"("input_tokens":120)";
    if (const auto at = body.find(fixed); at != std::string::npos) {
        body.replace(at, fixed.size(), std::format(R"("input_tokens":{})", context));
    }
    return {.status = 200,
            .content_type = "text/event-stream",
            .body = std::move(body),
            .event_gap = 2ms};
}

HttpResponse refusal() {
    return {.status = 400,
            .content_type = "application/json",
            .body = R"({"type":"error","error":{"type":"invalid_request_error","message":"no"}})",
            .event_gap = {}};
}

bool is_compact(const HttpRequest& r) {
    return r.body.contains("Summarise this session so an agent");
}

HttpResponse answer(Script& s, const HttpRequest& r) {
    if (r.method == "GET") {
        return {.status = 200,
                .content_type = "application/json",
                .body = models_json(std::vector<std::string>{kModel}),
                .event_gap = {}};
    }
    if (r.body.contains("You are the judge of an autonomous engineering run")) {
        return reply({Say{R"({"verdict":"met","gaps":[],"progress":true})"}});
    }
    if (is_compact(r)) {
        if (s.on_compact) {
            s.on_compact();
        }
        return s.summary;
    }
    const std::scoped_lock lock(s.mutex);
    if (s.next >= s.turns.size()) {
        return refusal();
    }
    const auto& turn = s.turns[s.next++];
    return reply(turn.blocks, turn.context);
}

// Keeps the notices, and does `then` when main calls the tool with this id.
class Watch final : public agent::Observer {
public:
    void on_notice(std::string_view text) override { notices.emplace_back(text); }

    void on_tool(std::string_view /*agent*/, const provider::ToolCall& call) override {
        if (then && call.id == at) {
            then();
        }
    }

    std::vector<std::string> notices;
    std::string at;
    std::function<void()> then;
};

struct Rig {
    std::shared_ptr<Script> script = std::make_shared<Script>();
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;
    SealedEnv env{world};
    Watch watch; // outlives the sessions

    explicit Rig(std::vector<Turn> turns, bool forge = true)
        : provider(start(*this, std::move(turns)))
        , repo(make_repo(forge))
        , world(make_world(provider->base_url())) {}

    // With a logged-in `gh` whose PR #12 is open and green, and merges.
    static LolWorld make_world(const std::string& url) {
        LolWorld world{url};
        const auto bin = world.home() / "bin";
        std::filesystem::create_directories(bin);
        std::ofstream(bin / "gh")
            << "#!/bin/sh\n"
               "case \"$*\" in\n"
               "*'object(oid:'*) echo '"
            << kNoChecks
            << "' ;;\n" // the merge starts nothing on main
               "*graphql*) cat '" LOL_E2E_FIXTURES "/../../fixtures/gh/status_green.json' ;;\n"
               "'pr create '*) echo https://github.com/acme/widget/pull/12 ;;\n"
               "*compare/main...*) echo 0 ;;\n" // the head contains main's tip
               "'pr merge '*) ;;\n"
               "'pr view '*) echo '{\"state\":\"MERGED\",\"mergeCommit\":{\"oid\":\"abc\"},"
               "\"url\":\"https://github.com/acme/widget/pull/12\"}' ;;\n"
               "*) echo 'Logged in to github.com as e2e' ;;\n"
               "esac\n";
        std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
        world.path_first(bin);
        world.set("LOL_TEST_CLOCK_SPEED=2000"); // how often it looks at what a merge started
        return world;
    }

    static std::unique_ptr<FakeProvider> start(Rig& rig, std::vector<Turn> turns) {
        rig.script->turns = std::move(turns);
        rig.script->summary = reply({Say{"THE-SUMMARY"}});
        auto provider = FakeProvider::start(
            [script = rig.script](const HttpRequest& r) { return answer(*script, r); });
        REQUIRE(provider.has_value());
        return std::move(*provider);
    }

    static FixtureRepo make_repo(bool forge) {
        auto repo = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(repo.has_value());
        if (forge) {
            REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
        }
        return std::move(*repo);
    }

    [[nodiscard]] std::unique_ptr<app::Session> open(bool resume = false) {
        cli::Run run;
        if (resume) {
            run.resume = "last";
        }
        return open_session(repo.root(), &watch, run);
    }

    [[nodiscard]] std::size_t compactions() const {
        const auto all = provider->requests();
        return static_cast<std::size_t>(std::ranges::count_if(all, is_compact));
    }

    // The main agent's request that carries the result of the call with this id first.
    [[nodiscard]] std::string after(std::string_view call) const {
        const auto result = std::format(R"("tool_use_id":"{}")", call);
        for (const auto& r : provider->requests()) {
            if (r.body.contains(result) && !is_compact(r)) {
                return r.body;
            }
        }
        FAIL("no request after " << call);
        return {};
    }

    [[nodiscard]] std::size_t told(std::string_view what) const {
        return static_cast<std::size_t>(
            std::ranges::count_if(watch.notices, [&](const auto& n) { return n.contains(what); }));
    }
};

} // namespace

TEST_CASE("e2e: a plan whose PR merged is compacted once, before the first slice", "[e2e][plan]") {
    Rig r({plan(),
           create(),
           merge(),
           bash("look", "ls", kBig),
           write("slice", "src/a.txt"),
           bash("more", "ls", kBig),
           done()});
    const auto session = r.open();
    r.watch.at = "merge";
    r.watch.then = [&] { session->queue("QUEUED-LINE", "QUEUED-LINE"); };
    const auto out = session->run_line("/goal build THE-GOAL");
    INFO(out.report);
    CHECK(out.exit == app::Exit::done);
    CHECK(r.compactions() == 1);
    CHECK(r.told("the plan has landed: compacted") == 1);

    CHECK(r.after("create").contains("PLANNING-CHATTER"));
    const auto next = r.after("merge");
    CHECK(next.contains("THE-SUMMARY"));
    CHECK(next.contains("build THE-GOAL"));
    CHECK(next.contains(kPlanDir));
    CHECK(next.contains("PR #12 merged"));
    CHECK(next.contains("QUEUED-LINE"));
    CHECK_FALSE(next.contains("PLANNING-CHATTER"));
}

TEST_CASE("e2e: /feature alone builds the plan this session wrote, once", "[e2e][plan]") {
    Rig r({write("overview", std::string{kPlanDir} + "/overview.md"),
           write("status", std::string{kPlanDir} + "/status.yml"),
           done(),
           write("slice", "src/a.txt"),
           done()});
    {
        const auto session = r.open();
        const auto none = session->run_line("/feature");
        INFO(none.report);
        CHECK(none.exit != app::Exit::done);
        CHECK(none.report.contains("type a goal"));
        CHECK(r.provider->requests().size() ==
              static_cast<std::size_t>(std::ranges::count(
                  r.provider->requests(), std::string{"GET"}, &HttpRequest::method)));
        REQUIRE(session->run_line("/planx THE-GOAL").exit == app::Exit::done);
    }
    const auto session = r.open(/*resume=*/true); // another lol knows it, too
    const auto out = session->run_line("/feature");
    INFO(out.report);
    CHECK(out.exit == app::Exit::done);
    CHECK(r.after("slice").contains(std::format("{}/", kPlanDir)));
    const auto all = r.provider->requests();
    const auto judged = std::ranges::find_if(all, [](const HttpRequest& q) {
        return q.body.contains("You are the judge of an autonomous engineering run");
    });
    REQUIRE(judged != all.end());
    CHECK(judged->body.contains(kPlanDir)); // the goal it holds the run to, not "/feature"
    CHECK(session->run_line("/feature").report.contains("type a goal")); // it is built
}

TEST_CASE("e2e: without a PR flow the plan's commit is the moment", "[e2e][plan]") {
    Rig r({plan(),
           bash("look", "git add docs", kBig), // not committed yet
           bash("commit", "git commit -qm plan", kBig),
           write("slice", "src/a.txt"),
           done()},
          false);
    const auto session = r.open();
    const auto out = session->run_line("/goal build THE-GOAL");
    INFO(out.report);
    CHECK(out.exit == app::Exit::done);
    CHECK(r.compactions() == 1);
    CHECK(r.after("look").contains("PLANNING-CHATTER"));
    CHECK_FALSE(r.after("commit").contains("PLANNING-CHATTER"));
    CHECK(r.after("commit").contains(kPlanDir));
}

TEST_CASE("e2e: no compaction after a plan when it does not pay, is off, or no build follows",
          "[e2e][plan]") {
    std::string line = "/goal build THE-GOAL";
    std::string autocompact = "auto";
    int context = kBig;
    SECTION("a small context") {
        context = 5'000;
    }
    SECTION("/autocompact off") {
        autocompact = "off";
    }
    SECTION("/planx ends with its plan") {
        line = "/planx THE-GOAL";
    }
    SECTION("/feature is given one") {
        line = "/feature THE-GOAL";
    }
    SECTION("what a plain line planned is built when the user says so") {
        line = "plan THE-GOAL";
    }
    Rig r({plan(), create(), merge(context), write("slice", "src/a.txt"), done()});
    const auto session = r.open();
    REQUIRE(session->set_autocompact(autocompact));
    CHECK(session->run_line(line).exit == app::Exit::done);
    CHECK(r.after("merge").contains("PR #12 merged"));
    CHECK(r.compactions() == 0);
    CAPTURE(r.watch.notices);
    CHECK(r.watch.notices.empty());
    CHECK(r.after("merge").contains("PLANNING-CHATTER"));
}

TEST_CASE("e2e: when the summary after a plan fails, the run goes on with its full history",
          "[e2e][plan]") {
    Rig r({plan(), create(), merge(), bash("look", "ls", kBig), done()});
    r.script->summary = refusal();
    const auto session = r.open();
    CHECK(session->run_line("/goal build THE-GOAL").exit == app::Exit::done);
    CHECK(r.compactions() == 1); // not tried again before every request
    CHECK(r.told("could not compact") == 1);
    CHECK(r.after("merge").contains("PLANNING-CHATTER"));
}

TEST_CASE("e2e: an Esc during the summary after a plan leaves the history as it was",
          "[e2e][plan]") {
    Rig r({plan(), create(), merge(), bash("look", "ls", kBig), done()});
    r.script->summary.event_gap = 5s;
    const auto session = r.open();
    r.script->on_compact = [&] { session->cancel(); };
    CHECK(session->run_line("/goal build THE-GOAL").paused);
    CAPTURE(r.watch.notices);
    CHECK(r.watch.notices.empty());
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK(r.compactions() == 1);
    CHECK(r.after("merge").contains("PLANNING-CHATTER"));
}

TEST_CASE("e2e: a resume knows how far the plan was", "[e2e][plan]") {
    std::string stop_at;
    std::size_t before = 0;
    SECTION("after the hand-over it does not compact again") {
        stop_at = "look";
        before = 1;
    }
    SECTION("before it, the merge is still the moment") {
        stop_at = "wait";
    }
    Rig r({plan(),
           create(),
           bash("wait", "ls"),
           merge(),
           bash("look", "ls", kBig),
           bash("more", "ls", kBig),
           done()});
    {
        const auto session = r.open();
        r.watch.at = stop_at;
        r.watch.then = [&] { session->cancel(); };
        CHECK(session->run_line("/goal build THE-GOAL").paused);
    }
    r.watch.then = {};
    CHECK(r.compactions() == before);
    const auto session = r.open(true);
    CHECK(session->run_line("go on").exit == app::Exit::done);
    CHECK(r.compactions() == 1);
}
