// `lol -w <name>` end to end: creates the worktree, runs there, reuses it; a later start moves a
// merged, clean one to the trash and never deletes one (fixture with a bare remote). A worker's
// setup ends with lol, however lol ends.
#include "../support/children.hpp" // shared with the unit tests
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/live_session.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"
#include <sys/types.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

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
    CHECK(show(*first).contains("making the worktree wt1"));
    CHECK(show(*first).contains("no setup command in CLAUDE.md or AGENTS.md"));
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
    CHECK_FALSE(show(*second).contains("making the worktree")); // it is there
    CHECK_FALSE(show(*second).contains("no setup command"));    // said once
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
    const auto dir = repo->root() / (key + "-2");
    std::filesystem::create_directories(dir);
    const auto ran = world.run(dir, {"-p", "say hello"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    REQUIRE(ran->exit.code == 0);
    REQUIRE_FALSE((*provider)->requests().empty());
    for (const auto& r : (*provider)->requests()) {
        CHECK_FALSE(r.body.contains(key));
    }
}

TEST_CASE("e2e: lol -w refuses a name that holds a key, without quoting it", "[e2e]") {
    const ScriptedModel model{"claude-e2e-1"};
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const std::string key = "e2e-not-a-real-key"; // LolWorld's ANTHROPIC_API_KEY
    const auto ran = world.run(repo->root(), {"-w", key + "-2", "-p", "say hello"});
    REQUIRE(ran.has_value());
    CHECK(ran->exit.code == 2);
    CHECK_FALSE((ran->out + ran->err).contains(key));
    CHECK_FALSE(repo->git({"rev-parse", "--verify", "-q", "refs/heads/lol/" + key + "-2"}));
    CHECK_FALSE(std::filesystem::exists(repo->root() / ".claude" / "worktrees" / (key + "-2")));
}

TEST_CASE("e2e: the project's worktree setup gets no provider key", "[e2e]") {
    auto model = pwd_script();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    std::ofstream(repo->root() / "CLAUDE.md") << "## Commands\n```\n./setup.sh   # setup\n```\n";
    std::ofstream(repo->root() / "setup.sh")
        << "echo \"key=${ANTHROPIC_API_KEY-none}\" > setup-saw\n";
    std::filesystem::permissions(repo->root() / "setup.sh", std::filesystem::perms::owner_all);
    REQUIRE(repo->git({"add", "CLAUDE.md", "setup.sh"}).has_value());
    REQUIRE(repo->git({"commit", "-q", "-m", "setup"}).has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto ran = world.run(repo->root(), {"-w", "wt1", "-p", "where am I"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    CHECK(repo->read(".claude/worktrees/wt1/setup-saw") == "key=none\n");
}

namespace {

// Where the merged worktree is now: in place, or moved whole into the trash by a start's pruning.
std::optional<std::filesystem::path> find_worktree(const std::filesystem::path& root,
                                                   const std::string& name) {
    const auto home = root / ".claude" / "worktrees";
    if (std::filesystem::exists(home / name)) {
        return home / name;
    }
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(home / ".trash", ec)) {
        if (e.path().filename().string().ends_with("-" + name)) {
            return e.path();
        }
    }
    return std::nullopt;
}

} // namespace

TEST_CASE("e2e: a start never deletes a merged worktree or its branch; one with work of its own "
          "stays put",
          "[e2e]") {
    auto model = pwd_script();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = true});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    for (const auto* name : {"done1", "kept1"}) {
        REQUIRE(world.run(repo->root(), {"-w", name, "-p", "where am I"})->exit.code == 0);
    }
    const auto wt = repo->root() / ".claude" / "worktrees" / "done1";
    const auto kept = repo->root() / ".claude" / "worktrees" / "kept1";
    std::ofstream(wt / "NOTES") << "merged work\n";
    // Merged into origin/main, its remote branch deleted: what a cleanup looks for.
    for (const auto& args : std::vector<std::vector<std::string>>{
             {"-C", wt.string(), "add", "NOTES"},
             {"-C", wt.string(), "commit", "-q", "-m", "work"},
             {"-C", wt.string(), "push", "-q", "-u", "origin", "lol/done1"},
             {"-C", wt.string(), "push", "-q", "origin", "lol/done1:main"},
             {"push", "-q", "origin", "--delete", "lol/done1"},
             {"fetch", "-q", "origin"},
             {"-C", kept.string(), "reset", "-q", "--hard", "origin/main"},
         }) {
        const auto r = repo->git(args);
        INFO(r.error_or(""));
        REQUIRE(r.has_value());
    }
    // Merged too, but a file of its own would be lost with it.
    std::ofstream(kept / "LOCAL-NOTES") << "not in git\n";
    // The second start has a HOME of its own: its daily maintenance (the pruning) runs.
    const LolWorld fresh{(*provider)->base_url()};
    for (const auto* from : {&world, &fresh}) {
        const auto ran = from->run(repo->root(), {"-p", "where am I"});
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        REQUIRE(ran->exit.code == 0);
        // In place, or quarantined whole in .claude/worktrees/.trash/: never deleted.
        const auto now = find_worktree(repo->root(), "done1").value_or(std::filesystem::path{});
        REQUIRE_FALSE(now.empty());
        CHECK(std::filesystem::exists(now / "NOTES"));
        // Its work stays on a branch: lol/done1, or lol/trash/<secs>-done1 once it is in the
        // trash (the name is free again for a new `lol -w done1`).
        const auto branches = repo->git({"branch", "--list", "lol/done1", "lol/trash/*-done1"});
        REQUIRE(branches.has_value());
        CHECK(branches->contains("done1"));
        CHECK(std::filesystem::exists(kept / "LOCAL-NOTES"));
    }
}

namespace {

// Main starts a worker in a worktree whose setup starts a program of its own and never ends.
struct EndlessSetup {
    ScriptedModel model{"claude-e2e-1"};
    std::expected<FixtureRepo, std::string> repo =
        FixtureRepo::create("calc", {.with_origin = false});

    EndlessSetup() {
        model.main({{Call{"t0", "task", R"({"worktree":"w1","prompt":"AGENT-W do it"})"}},
                    {Say{"Stopped.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                         "nothing.\nNext: nothing."}}});
        REQUIRE(repo.has_value());
        std::ofstream(repo->root() / "CLAUDE.md")
            << "## Commands\n```\n./setup.sh   # setup\n```\n";
        std::ofstream(repo->root() / "setup.sh")
            << "#!/bin/sh\nsleep 1000 &\necho $! > pid.new && mv pid.new pid\nwait\n";
        std::filesystem::permissions(repo->root() / "setup.sh", std::filesystem::perms::owner_all);
        REQUIRE(repo->git({"add", "CLAUDE.md", "setup.sh"}).has_value());
        REQUIRE(repo->git({"commit", "-q", "-m", "setup"}).has_value());
    }

    // The program its setup started; 0 = none yet.
    [[nodiscard]] pid_t started() const {
        pid_t pid = 0;
        std::ifstream(repo->root() / ".claude/worktrees/w1/pid") >> pid;
        return pid;
    }
};

} // namespace

TEST_CASE("e2e: a kill -9 while a worker's worktree is set up leaves nothing of the setup running",
          "[e2e]") {
    EndlessSetup setup;
    auto provider = FakeProvider::start(setup.model.responder());
    REQUIRE(provider.has_value());
    const LolWorld world{(*provider)->base_url()};
    auto lol = world.start(setup.repo->root(), {"-p", "ship it"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    const bool began = lol->read_until(60s, [&] { return setup.started() != 0; });
    INFO("stderr so far:\n" << lol->err());
    INFO(setup.model.misses_text());
    REQUIRE(began);
    const auto pid = setup.started();
    REQUIRE_FALSE(lol::test::ended(pid));
    lol->signal(SIGKILL);
    // Failure first: only the shell died with lol, and what it had started ran on.
    const bool ended = within(3s, [pid] { return lol::test::ended(pid); });
    CHECK(ended);
    if (!ended) {
        ::kill(pid, SIGKILL); // ours to clean up, then
    }
    REQUIRE(lol->wait(10s).has_value());
}

TEST_CASE("e2e: a session that ends while a worktree is set up ends the setup before itself",
          "[app][e2e][concurrency]") {
    EndlessSetup setup;
    auto provider = FakeProvider::start(setup.model.responder());
    REQUIRE(provider.has_value());
    const LolWorld world{(*provider)->base_url()};
    const SealedEnv env{world};
    pid_t pid = 0;
    {
        const auto session = open_session(setup.repo->root());
        const std::jthread esc([&] { // once there is something to end
            (void)within(60s, [&] { return setup.started() != 0; });
            pid = setup.started();
            session->cancel();
        });
        (void)session->run_line("/goal ship it");
    } // who is told of its end (the guard, lol.db) is still there: a sanitizer would say
    REQUIRE(pid != 0);
    CHECK(lol::test::ended(pid));
}
