// `lol -w <name>` end to end: creates the worktree, runs there, reuses it, and a later start
// removes it once its branch is merged (fixture with a bare remote).
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>

using namespace lol::e2e;

namespace {

ScriptedModel pwd_script() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({
        {Call{"t0", "bash", R"({"command":"pwd; git branch --show-current"})"}},
        {Say{"Ran pwd.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: "
             "nothing."}},
    });
    model.judge({ScriptedModel::met()});
    return model;
}

} // namespace

TEST_CASE("e2e: lol -w creates a worktree on lol/<name>, runs in it, and reuses it", "[e2e]") {
    auto model = pwd_script();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = true});
    REQUIRE(repo.has_value());
    // A gitignored secret the worktree needs (06 § cold start).
    {
        std::ofstream(repo->root() / ".gitignore") << ".env\n";
        std::ofstream(repo->root() / ".env") << "TOKEN=fixture\n";
    }
    LolWorld world{(*provider)->base_url()};

    const auto first = world.run(repo->root(), {"-w", "wt1", "-p", "where am I"});
    REQUIRE(first.has_value());
    INFO(show(*first));
    INFO(model.misses_text());
    CHECK(first->exit.code == 0);
    const auto wt = repo->root() / ".claude" / "worktrees" / "wt1";
    CHECK(std::filesystem::is_directory(wt));
    CHECK(std::filesystem::exists(wt / ".env"));
    // .gitignore is not committed, so the worktree has no copy of it: the copied secret must
    // still be ignored there, or `git add -A` in the worktree would stage it.
    const auto wt_status = repo->git({"-C", wt.string(), "status", "--porcelain"});
    REQUIRE(wt_status.has_value());
    CHECK(wt_status->find(".env") == std::string::npos);
    CHECK(repo->git({"-C", wt.string(), "check-ignore", "-q", "--", ".env"}).has_value());
    const auto branch = repo->git({"-C", wt.string(), "branch", "--show-current"});
    REQUIRE(branch.has_value());
    CHECK(*branch == "lol/wt1\n");
    // The model's bash ran inside the worktree.
    bool ran_there = false;
    for (const auto& r : (*provider)->requests()) {
        ran_there = ran_there || r.body.find(wt.string()) != std::string::npos;
    }
    CHECK(ran_there);
    // lol's state stays out of git status.
    const auto status = repo->git({"status", "--porcelain"});
    REQUIRE(status.has_value());
    CHECK(status->find(".claude") == std::string::npos);

    const auto second = world.run(repo->root(), {"-w", "wt1", "-p", "where am I"});
    REQUIRE(second.has_value());
    INFO(show(*second));
    INFO(model.misses_text());
    CHECK(second->exit.code == 0);
}

TEST_CASE("e2e: a key in a directory's name is not in the prompt sent to a provider", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{"Nothing to do.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const std::string key = "e2e-not-a-real-key"; // LolWorld's ANTHROPIC_API_KEY
    const auto ran = world.run(repo->root(), {"-w", key + "-2", "-p", "say hello"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    REQUIRE(ran->exit.code == 0);
    REQUIRE_FALSE((*provider)->requests().empty());
    for (const auto& r : (*provider)->requests()) {
        CHECK_FALSE(r.body.contains(key));
    }
}

TEST_CASE("e2e: a start leaves a merged worktree and its branch alone", "[e2e]") {
    auto model = pwd_script();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = true});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    REQUIRE(world.run(repo->root(), {"-w", "done1", "-p", "where am I"})->exit.code == 0);
    const auto wt = repo->root() / ".claude" / "worktrees" / "done1";
    std::ofstream(wt / "NOTES") << "merged work\n";
    // Merged into origin/main, its remote branch deleted: what a cleanup would look for.
    for (const auto& args : std::vector<std::vector<std::string>>{
             {"-C", wt.string(), "add", "NOTES"},
             {"-C", wt.string(), "commit", "-q", "-m", "work"},
             {"-C", wt.string(), "push", "-q", "-u", "origin", "lol/done1"},
             {"-C", wt.string(), "push", "-q", "origin", "lol/done1:main"},
             {"push", "-q", "origin", "--delete", "lol/done1"},
         }) {
        const auto r = repo->git(args);
        INFO(r.error_or(""));
        REQUIRE(r.has_value());
    }
    // The second start has a HOME of its own: its daily maintenance has not run yet.
    const LolWorld fresh{(*provider)->base_url()};
    for (const auto* from : {&world, &fresh}) {
        const auto ran = from->run(repo->root(), {"-p", "where am I"});
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        REQUIRE(ran->exit.code == 0);
        CHECK(std::filesystem::exists(wt / "NOTES"));
        const auto branches = repo->git({"branch", "--list", "lol/done1"});
        REQUIRE(branches.has_value());
        CHECK(branches->contains("lol/done1"));
    }
}
