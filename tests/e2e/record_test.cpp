// The first request waits for no git, and nothing the user has not committed is lost for it: what
// they save while the model thinks is theirs too (contracts § 4).
#include "support/repl.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view kMine = "the user's half-done work\n";

Call bash(std::string id, std::string_view command) {
    return Call{std::move(id), "bash", std::format(R"({{"command":{}}})", json_quote(command))};
}

void put(const std::filesystem::path& path) {
    std::ofstream(path, std::ios::binary) << kMine;
}

// A `git`, first on PATH. While hold() is on, a call whose arguments hold `what` waits.
class HeldGit {
public:
    HeldGit(LolWorld& world, std::string_view what, std::string_view then = "exec /usr/bin/git")
        : dir_(world.home() / "held-git") {
        std::filesystem::create_directories(dir_);
        std::ofstream(dir_ / "git")
            << std::format("#!/bin/sh\n"
                           "case \" $* \" in *' {1} '*)\n"
                           "  if [ -e '{0}/hold' ]; then touch '{0}/held'; fi\n"
                           "  while [ -e '{0}/hold' ]; do sleep 0.02; done\n"
                           "  {2} \"$@\" ;;\n"
                           "esac\n"
                           "exec /usr/bin/git \"$@\"\n",
                           dir_.string(),
                           what,
                           then);
        std::filesystem::permissions(dir_ / "git", std::filesystem::perms::owner_all);
        world.set("PATH=" + dir_.string() + ":/usr/bin:/bin");
        hold();
    }

    void hold() const { std::ofstream(dir_ / "hold") << ""; }

    void release() const { std::filesystem::remove(dir_ / "hold"); }

    [[nodiscard]] bool held() const { return std::filesystem::exists(dir_ / "held"); }

private:
    std::filesystem::path dir_;
};

constexpr std::string_view kGateDiff = "--no-ext-diff";
constexpr std::string_view kUserStatus = "--no-optional-locks";

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    [[nodiscard]] std::size_t asked() const {
        std::size_t n = 0;
        for (const auto& r : provider->requests()) {
            n += r.method == "POST" ? 1U : 0U;
        }
        return n;
    }

    [[nodiscard]] std::string result_of(std::string_view call) const {
        const auto sent = sent_tool_result(provider->requests(), call);
        return sent ? sent->text : std::string{"<no result was sent>"};
    }

    [[nodiscard]] bool has(std::string_view file) const {
        return std::filesystem::exists(repo.root() / file);
    }
};

Rig rig(std::vector<ScriptedModel::Turn> turns) {
    ScriptedModel model{"claude-e2e-1"};
    model.main(std::move(turns));
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    return Rig{.model = std::move(model),
               .provider = std::move(*provider),
               .repo = std::move(*repo),
               .world = LolWorld{url}};
}

constexpr std::string_view kRefused = "the user's uncommitted";

} // namespace

TEST_CASE("e2e: the first request goes out while git still reads, a deletion does not", "[e2e]") {
    Rig r = rig({{bash("look", "echo ran > ran.txt; rm notes.txt")}, {Say{report("Left it.")}}});
    put(r.repo.root() / "notes.txt");
    const HeldGit git{r.world, kGateDiff};

    auto lol = r.world.start(r.repo.root(), {"-p", "--json", "What is here?"}, false);
    REQUIRE(lol.has_value());
    const bool asked = within(20s, [&] { return r.asked() > 0; });
    CHECK(asked);
    CHECK(git.held());
    REQUIRE(lol->wait_for_output(R"({"t":"tool")", 20s)); // lol has the command now
    CHECK_FALSE(within(1s, [&] { return r.has("ran.txt") || !r.has("notes.txt"); }));
    put(r.repo.root() / "late.txt");
    git.release();

    CHECK(lol->wait(60s).transform([](const auto& e) { return e.code; }) == 0);
    INFO(r.result_of("look"));
    CHECK(r.result_of("look").contains(kRefused));
    CHECK(r.has("notes.txt"));
}

TEST_CASE("e2e: what the user saves while the model thinks is theirs", "[e2e]") {
    Rig r = rig({{bash("rm", "rm late.txt")},
                 {bash("restore", "git restore calc.sh")},
                 {Say{report("Left them.")}}});
    const HeldGit git{r.world, kGateDiff};

    auto lol = r.world.start(r.repo.root(), {"-p", "What is here?"}, false);
    REQUIRE(lol.has_value());
    REQUIRE(within(20s, [&] { return r.asked() > 0; }));
    put(r.repo.root() / "late.txt");
    put(r.repo.root() / "calc.sh");
    git.release();

    REQUIRE(lol->wait(60s).has_value());
    CHECK(r.result_of("rm").contains(kRefused));
    CHECK(r.result_of("restore").contains(kRefused));
    CHECK(r.has("late.txt"));
    CHECK(r.repo.read("calc.sh") == kMine);
}

TEST_CASE("e2e: a git that fails leaves the user's files as safe as before", "[e2e]") {
    Rig r = rig({{bash("rm", "rm notes.txt")}, {Say{report("Left it.")}}});
    put(r.repo.root() / "notes.txt");
    const HeldGit git{r.world, kUserStatus, "echo broken >&2; exit 3; :"};
    git.release();

    const auto ran = r.world.run(r.repo.root(), {"-p", "What is here?"});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << r.result_of("rm"));
    CHECK(ran->exit.code == 0);
    CHECK(r.result_of("rm").contains("refused"));
    CHECK(r.has("notes.txt"));
}

TEST_CASE("e2e: lol killed before its first command leaves everything the user's", "[e2e]") {
    Rig r = rig({{bash("never", "rm notes.txt")},
                 {bash("rm", "rm notes.txt")},
                 {bash("rm2", "rm between.txt")},
                 {Say{report("Left them.")}}});
    put(r.repo.root() / "notes.txt");
    const HeldGit git{r.world, kGateDiff};
    auto lol = r.world.start(r.repo.root(), {"-p", "What is here?"}, false);
    REQUIRE(lol.has_value());
    REQUIRE(within(20s, [&] { return r.asked() > 0; }));
    lol->signal(SIGKILL);
    REQUIRE(lol->wait(20s).has_value());
    CHECK(r.has("notes.txt"));
    put(r.repo.root() / "between.txt"); // while nothing runs
    git.release();

    const auto ran = r.world.run(r.repo.root(), {"-c", "-p", "go on"});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << r.model.misses_text());
    CHECK(ran->exit.code == 0);
    // Both removals were tried, and refused: their files are still there for that reason.
    CHECK(r.result_of("rm").contains(kRefused));
    CHECK(r.result_of("rm2").contains(kRefused));
    CHECK(r.has("notes.txt"));
    CHECK(r.has("between.txt"));
}

TEST_CASE("e2e: a second request in the REPL records again, and a line typed meanwhile arrives",
          "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{bash("mine", "echo lol > made.txt")},
                {Say{report("first done")}},
                {bash("rm", "rm later.txt; rm made.txt")},
                {Say{report("second done")}},
                {Say{report("heard it")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const HeldGit git{repl.world(), kGateDiff};
    git.release();
    repl.start();
    repl.type("make a file");
    REQUIRE(repl.done());
    REQUIRE(std::filesystem::exists(repl.root() / "made.txt"));

    put(repl.root() / "later.txt"); // between two requests: the user's
    git.hold();
    repl.mark();
    const auto before = repl.asked().size();
    repl.type("look again");
    REQUIRE(within(20s, [&] {
        (void)repl.shows("\x01never\x01", 20ms);
        return repl.asked().size() > before;
    }));
    repl.type("TYPED-MEANWHILE");
    git.release();
    REQUIRE(repl.done());
    CHECK(std::filesystem::exists(repl.root() / "later.txt"));
    CHECK(repl.asked_with("TYPED-MEANWHILE") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a git slower than the probe's limit holds no run for ever", "[e2e][slow]") {
    Rig r = rig({{bash("rm", "rm notes.txt")}, {Say{report("Left it.")}}});
    put(r.repo.root() / "notes.txt");
    const HeldGit git{r.world, kUserStatus}; // never released: killed at the limit
    r.world.set("LOL_TEST_PROBE_S=1");       // the limit, 10 s in use

    const auto from = std::chrono::steady_clock::now();
    const auto ran = r.world.run(r.repo.root(), {"-p", "What is here?"});
    REQUIRE(ran.has_value());
    CHECK(ran->exit.code == 0);
    CHECK(std::chrono::steady_clock::now() - from < 60s);
    INFO(r.result_of("rm"));
    CHECK(r.result_of("rm").contains("refused"));
    CHECK(r.has("notes.txt"));
}

TEST_CASE("e2e: a line typed while lol records that asks for a deletion is heard", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{bash("rm", "rm later.txt")}, {Say{report("removed it")}}, {Say{report("heard")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    put(repl.root() / "later.txt");
    const HeldGit git{repl.world(), kGateDiff};
    git.release();
    repl.start();
    git.hold();
    const auto before = repl.asked().size();
    repl.type("look around");
    REQUIRE(within(20s, [&] {
        (void)repl.shows("\x01never\x01", 20ms);
        return repl.asked().size() > before;
    }));
    repl.type("delete later.txt too"); // the `rm` waits for the record meanwhile
    REQUIRE(repl.shows("delete later.txt too"));
    git.release();
    REQUIRE(repl.done());
    CHECK_FALSE(std::filesystem::exists(repl.root() / "later.txt"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: with a background command running, the run records before it asks", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"bg", "bash", R"({"command":"sleep 60","background":true})"}},
                {Say{report("started it")}},
                {Say{report("second done")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const HeldGit git{repl.world(), kGateDiff};
    git.release();
    repl.start();
    repl.type("start it");
    REQUIRE(repl.done());

    git.hold();
    repl.mark();
    const auto before = repl.asked().size();
    repl.type("next");
    REQUIRE(within(20s, [&] { return git.held(); }));
    // What the command writes from now on is the run's: nothing may go out before the record.
    CHECK_FALSE(within(1s, [&] {
        (void)repl.shows("\x01never\x01", 20ms);
        return repl.asked().size() > before;
    }));
    git.release();
    REQUIRE(repl.done());
    CHECK(repl.asked().size() > before);
    CHECK(repl.quit());
}

TEST_CASE("e2e: what the user saves while a run stands still is theirs when it goes on", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.judge({ScriptedModel::met()});
    const Gate gate{"", "step"};
    model.main({{Call{"wait", "bash", gate.bash()}},
                {Call{"look", "read", R"({"path":"mine.txt"})"}},
                {bash("rm", "rm mine.txt")},
                {Say{report("tried")}}});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start();
    repl.type("work on it");
    REQUIRE(repl.reaches(here)); // recorded: the call waits for nothing more
    repl.esc();
    REQUIRE(repl.shows("⏸ paused"));
    put(repl.root() / "mine.txt"); // while the run stands still
    repl.type("go on");
    REQUIRE(repl.shows("judge: met"));
    // A checkpoint after the plain `read` must not have made the file the run's.
    CHECK(std::filesystem::exists(repl.root() / "mine.txt"));
    CHECK(repl.quit());
}
