// A start waits for no git, no gh and no slow model list: the prompt comes up, the first request
// goes out, and what they say is folded in when it comes.
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/gate.hpp"
#include "support/held_git.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view kStatus = "--porcelain=v2"; // the start's own look at the checkout
constexpr std::string_view kEnvironment = "branch main";
constexpr std::string_view kNobodyThere = "away (`lol -p`)";
constexpr std::string_view kOffersPr = R"("name":"pr")";
constexpr std::string_view kPicked = "The staff was picked while you worked";

ScriptedModel answers(std::size_t turns) {
    ScriptedModel model{"claude-e2e-1"};
    std::vector<ScriptedModel::Turn> script;
    for (std::size_t i = 0; i < turns; ++i) {
        script.push_back({Say{report("ANSWERED")}});
    }
    model.main(std::move(script));
    model.judge({ScriptedModel::met()});
    return model;
}

std::vector<std::string> posts(const FakeProvider& provider) {
    std::vector<std::string> out;
    for (const auto& r : provider.requests()) {
        if (r.method == "POST") {
            out.push_back(r.body);
        }
    }
    return out;
}

} // namespace

TEST_CASE("e2e: a git that hangs holds the first request, not the prompt", "[e2e]") {
    Repl repl{answers(2)};
    const HeldGit git{repl.world(), kStatus};
    repl.start();                                   // the prompt, while git hangs
    CHECK(within(60s, [&] { return git.held(); })); // it may start after the prompt
    repl.type("THE-GOAL");
    CHECK_FALSE(repl.sends("THE-GOAL", 1s)); // it holds the checkout's state, or says why not
    git.release();
    REQUIRE(repl.done());
    REQUIRE_FALSE(repl.asked().empty());
    CHECK(repl.asked().front().contains(kEnvironment));
    CHECK_FALSE(repl.asked().front().contains(kNobodyThere));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a lol that leaves while git holds the index leaves no lock", "[e2e]") {
    // A lock as git's own: gone when it is asked to end, there for good after a KILL. Then the
    // user's next commit fails: "Another git process seems to be running".
    Repl repl{answers(1)};
    const auto lock = repl.root() / ".git" / "index.lock";
    const HeldGit git{repl.world(),
                      kStatus,
                      "trap 'rm -f .git/index.lock; exit 143' TERM; touch .git/index.lock; "
                      "sleep 60 & wait; :"};
    git.release();
    repl.start();
    REQUIRE(within(60s, [&] { return std::filesystem::exists(lock); }));
    CHECK(repl.quit());
    CHECK_FALSE(std::filesystem::exists(lock));
}

TEST_CASE("e2e: Esc while the first request waits for git pauses at once and keeps the goal",
          "[e2e]") {
    Repl repl{answers(2)};
    const HeldGit git{repl.world(), kStatus};
    repl.start();
    repl.type("/goal THE-GOAL");
    REQUIRE(repl.shows("THE-GOAL"));
    repl.esc();
    CHECK(repl.shows("⏸ paused", 5s)); // git still hangs
    CHECK(repl.asked().empty());
    git.release();
    repl.type("go on");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("THE-GOAL") > 0);
    CHECK(repl.asked().front().contains(kEnvironment));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a line entered just before /exit is there for lol -c", "[e2e]") {
    Repl repl{answers(1)};
    const HeldGit git{repl.world(), kStatus};
    repl.start();
    repl.type("/goal THE-GOAL");
    auto db = lol::store::Db::open(repl.world().home() / ".lol" / "lol.db").value();
    REQUIRE(within(20s, [&] { // its run has begun, and waits for git
        (void)repl.shows("\x01never\x01", 20ms);
        const auto session = lol::store::sessions::get(db, 1);
        return session && session->title == "/goal THE-GOAL";
    }));
    CHECK(repl.quit());
    CHECK(repl.asked().empty());
    git.release();

    repl.start({"-c"}); // cut short, like any run: it goes on by itself
    CHECK(repl.shows("going on with: THE-GOAL"));
    REQUIRE(repl.done());
    CHECK(repl.asked_with("THE-GOAL") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a start waits for gh's login until gh has said yes here once", "[e2e]") {
    const auto model = answers(1);
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/example/calc.git"}));
    LolWorld world{(*provider)->base_url()};
    const auto ok = world.home() / "gh-is-logged-in";
    std::ofstream(ok) << "";
    const HeldProgram gh{
        world, "gh", "auth token", std::format("[ -e '{}' ]; exit $?", ok.string())};

    const auto ask = [&](bool gh_hangs = false) {
        const auto before = posts(**provider).size();
        auto lol = world.start(repo->root(), {"-p", "hello"}, false);
        REQUIRE(lol.has_value());
        REQUIRE(lol->read_until(
            60s, [&] { return posts(**provider).size() > before && (!gh_hangs || gh.held()); }));
        gh.release(); // held, it had no say in the first request
        const auto exit = lol->wait(60s);
        INFO(lol->out() << lol->err());
        CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
        return posts(**provider)[before].contains(kOffersPr);
    };

    gh.release();
    CHECK(ask()); // the first start here waits for the answer
    CHECK(posts(**provider).front().contains(kNobodyThere));

    gh.hold();
    CHECK(ask(/*gh_hangs=*/true));

    // Logged out: that start finds out beside its first request, and the next one offers none.
    std::filesystem::remove(ok);
    CHECK(ask());
    CHECK_FALSE(ask());
    // A no is asked again and waited for: the user may have logged in since.
    std::ofstream(ok) << "";
    CHECK(ask());
}

TEST_CASE("e2e: a provider key in GITHUB_TOKEN is still gh's login; another one gh never sees",
          "[e2e]") {
    const auto model = answers(1);
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/example/calc.git"}));
    LolWorld world{(*provider)->base_url()};
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << std::format("[hub]\nurl = \"{0}\"\nkey = \"$GITHUB_TOKEN\"\n"
                       "[other]\nurl = \"{0}\"\nkey = \"$OTHER_KEY\"\n",
                       (*provider)->base_url());
    world.set("GITHUB_TOKEN=e2e-hub-key-not-real");
    world.set("OTHER_KEY=e2e-other-key-not-real");
    const HeldProgram gh{world,
                         "gh",
                         "auth token",
                         R"([ -n "$GITHUB_TOKEN" ] && [ -z "${OTHER_KEY+set}" ]; exit $?)"};
    gh.release();
    const auto ran = world.run(repo->root(), {"-m", "hub/claude-e2e-1", "-p", "hello"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    REQUIRE_FALSE(posts(**provider).empty());
    CHECK(posts(**provider).front().contains(kOffersPr));
}

TEST_CASE("e2e: a slow model list holds no first request: its staff joins the run later",
          "[e2e][staff]") {
    const auto listed = [](std::string_view id, double usd) {
        return std::format(
            R"({{"data":[{{"type":"model","id":"{0}","max_input_tokens":1000000,"max_tokens":32000,)"
            R"("supported_parameters":["tools"],"pricing":{{"prompt":"{1:.12f}",)"
            R"("completion":"{1:.12f}","input_cache_read":"{1:.12f}"}}}}],"has_more":false}})",
            id,
            usd / 1e6);
    };
    ScriptedModel model{"glm-e2e"};
    // Main takes short steps until it is told of the staff, then starts the worker.
    const ScriptedModel::Turn step{Call{"step", "bash", R"({"command":"sleep 0.1"})"}};
    model.main(std::vector<ScriptedModel::Turn>(200, step));
    std::atomic<bool> told{false};
    model.agent("CODE-IT", {{Say{"Status: done"}}});
    model.judge({ScriptedModel::met()});
    auto main = FakeProvider::start([&, answer = model.responder()](const HttpRequest& r) {
        if (r.body.contains(kPicked) && !told.exchange(true)) {
            std::vector<ScriptedModel::Turn> rest(assistant_turns(r.body), step);
            rest.push_back(
                {Call{"t", "task", R"({"role":"worker","prompt":"CODE-IT","why":"slice"})"}});
            rest.push_back({Say{report("built")}});
            model.main(std::move(rest));
        }
        return r.target.contains("/models") ? HttpResponse{.body = listed("glm-e2e", 1)}
                                            : answer(r);
    });
    REQUIRE(main.has_value());
    // Its list comes once main's first request is out.
    auto slow = FakeProvider::start([&, answer = model.responder()](const HttpRequest& r) {
        if (r.target.contains("/models")) {
            (void)within(20s, [&] { return !posts(**main).empty(); });
            return HttpResponse{.body = listed("muse-e2e", 0.1)};
        }
        return answer(r);
    });
    REQUIRE(slow.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*main)->base_url()};
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << std::format("[one]\nurl = \"{}\"\nkey = \"KEY-ONE-0123456789\"\n"
                       "[two]\nurl = \"{}\"\nkey = \"KEY-TWO-0123456789\"\n",
                       (*main)->base_url(),
                       (*slow)->base_url());
    {
        auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
        REQUIRE(lol::store::kv::set(*db,
                                    "epoch.eci:v1",
                                    "Display name,eci,eci_ci_low,eci_ci_high\n"
                                    "GLM E2E,157,155,159\nMuse E2E,160,158,162\n"));
        REQUIRE(lol::store::kv::set(
            *db, "epoch.eci:v1:fetched", std::format(R"({{"at":{},"etag":""}})", now)));
    }

    const auto ran = world.run(repo->root(), {"-m", "one/glm-e2e", "-p", "MAIN-GOAL build it"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    INFO(model.misses_text());
    CHECK(ran->exit.code == 0);
    const auto asked = posts(**main);
    REQUIRE_FALSE(asked.empty());
    CHECK_FALSE(asked.front().contains("two/muse-e2e")); // it went ahead without
    const auto first =
        std::ranges::find_if(asked, [](const std::string& body) { return body.contains(kPicked); });
    REQUIRE(first != asked.end());
    CHECK(first->contains("two/muse-e2e"));
    std::size_t worker = 0;
    for (const auto& body : posts(**slow)) {
        worker += body.contains("CODE-IT") ? 1U : 0U;
    }
    CHECK(worker > 0); // and the worker spawned after it runs on the pick
}

TEST_CASE("e2e: a model in no list that loaded: the provider that did not answer is named",
          "[e2e]") {
    const auto model = answers(1);
    auto up = FakeProvider::start(model.responder());
    REQUIRE(up.has_value());
    auto down = FakeProvider::start([](const HttpRequest&) {
        return HttpResponse{.status = 400, .body = R"({"error":{"message":"LIST-IS-DOWN"}})"};
    });
    REQUIRE(down.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*up)->base_url()};
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << std::format("[one]\nurl = \"{}\"\nkey = \"KEY-ONE-0123456789\"\n"
                       "[two]\nurl = \"{}\"\nkey = \"KEY-TWO-0123456789\"\n",
                       (*up)->base_url(),
                       (*down)->base_url());
    const auto ran = world.run(repo->root(), {"-p", "hello", "-m", "haiku"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 2);
    CHECK(ran->err.contains("no model matches \"haiku\" in the lists that loaded; two: "));
}
