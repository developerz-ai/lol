// A run that destroys the user's database, and what is left of it (decision 010, as amended).
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <SQLiteCpp/Database.h>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

constexpr const char* kModel = "claude-e2e-1";
constexpr const char* kDone = "Reset it.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                              "nothing.\nNext: nothing.";
constexpr std::string_view kBefore = "As it was before: ";

Call bash(std::string_view command) {
    return {"t0", "bash", std::format(R"({{"command":"{}"}})", command)};
}

struct Rig {
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    [[nodiscard]] fs::path file() const { return repo.root() / "instance/app.sqlite"; }

    [[nodiscard]] fs::path copies() const { return world.home() / ".lol/data"; }

    [[nodiscard]] Captured run(std::vector<std::string> args) const {
        const auto ran = world.run(repo.root(), std::move(args));
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        return *ran;
    }
};

// A checkout with three posts in a database that git ignores.
Rig rig(const ScriptedModel& model) {
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    Rig r{.provider = std::move(*provider), .repo = std::move(*repo), .world = LolWorld{url}};
    fs::create_directories(r.repo.root() / ".git/info");
    std::ofstream(r.repo.root() / ".git/info/exclude") << "instance/\n";
    fs::create_directories(r.repo.root() / "instance");
    SQLite::Database db(r.file(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db.exec("CREATE TABLE posts(title TEXT); INSERT INTO posts VALUES('a'),('b'),('c')");
    return r;
}

int posts(const fs::path& file) {
    SQLite::Database db(file, SQLite::OPEN_READONLY);
    return db.execAndGet("SELECT count(*) FROM posts").getInt();
}

// Databases that another program writes to: lol waits a second for each, so a stop comes in the
// middle of the copies.
std::vector<SQLite::Database> locked(const Rig& r) {
    std::vector<SQLite::Database> out;
    for (int i = 0; i < 8; ++i) {
        auto& db = out.emplace_back((r.repo.root() / std::format("instance/{}.db", i)).string(),
                                    SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec("CREATE TABLE t(v); BEGIN EXCLUSIVE");
    }
    return out;
}

// `lol -p` stopped while it copies; how long it took to end.
std::chrono::milliseconds stop_in_the_copies(const Rig& r) {
    auto child = r.world.start(r.repo.root(), {"-p", "make a file"}, /*pty=*/false);
    REQUIRE(child.has_value());
    REQUIRE(child->read_until(60s, [&r] {
        std::error_code none_yet;
        const fs::directory_iterator runs(r.copies(), none_yet);
        return !none_yet && runs != fs::directory_iterator{};
    }));
    const auto at = std::chrono::steady_clock::now();
    child->signal(SIGTERM);
    REQUIRE(child->wait(60s).has_value());
    INFO(child->out());
    INFO(child->err());
    CHECK(child->out().starts_with("stopped by SIGTERM"));
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 at);
}

// The path that the report gives for the copy.
fs::path copy_in(std::string_view report) {
    const auto at = report.find(kBefore);
    REQUIRE(at != std::string_view::npos);
    const auto from = at + kBefore.size();
    return report.substr(from, report.find('\n', from) - from);
}

} // namespace

TEST_CASE("e2e: a database the run deleted is there as it was, also after a stop", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{bash("rm -f instance/app.sqlite; cp instance/none instance/app.sqlite; true")},
                {bash("echo gone > instance/app.sqlite")},
                {Say{kDone}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(model);
    CHECK(r.run({"-p", "--max-turns", "1", "clean this up"}).exit.code == 3);
    CHECK_FALSE(fs::exists(r.file()));
    // It goes on with the first copy: the next one would be of what it left.
    const auto done = r.run({"-p", "-c"});
    CHECK(done.out.contains("Database files changed since this run began: instance/app.sqlite "
                            "(replaced)."));
    const auto copy = copy_in(done.out);
    CHECK(posts(copy) == 3);
    CHECK_FALSE(copy.string().starts_with(r.repo.root().string()));
    CHECK((fs::status(r.copies()).permissions() & fs::perms::all) == fs::perms::owner_all);
}

TEST_CASE("e2e: a run that leaves the database alone leaves no copy of it", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{bash("echo x > made.txt")}, {Say{kDone}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(model);
    const auto done = r.run({"-p", "make a file"});
    CHECK_FALSE(done.out.contains("Database files"));
    CHECK(posts(r.file()) == 3);
    CHECK((!fs::exists(r.copies()) || fs::is_empty(r.copies())));
}

TEST_CASE("e2e: a commit after a run was stopped in the middle of its copies is not the run's",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{bash("echo x > made.txt")}, {Say{kDone}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(model);
    std::ofstream(r.repo.root() / "test_fee.py") << "def test_fee():\n    assert fee(1) == 1\n";
    REQUIRE(r.repo.git({"add", "-A"}));
    REQUIRE(r.repo.git({"commit", "-qm", "a test"}));
    {
        const auto busy = locked(r);
        (void)stop_in_the_copies(r);
    }
    REQUIRE(r.repo.git({"rm", "-q", "test_fee.py"}));
    REQUIRE(r.repo.git({"commit", "-qm", "the user takes a test out"}));
    const auto done = r.run({"-p", "-c"});
    INFO(show(done));
    CHECK(done.exit.code == 0);
    CHECK_FALSE(done.out.contains("Gate loosened"));
}

TEST_CASE("e2e: a stop ends the copies that are made before the first turn, too", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{kDone}}});
    const auto r = rig(model);
    // With a server that may write, lol copies before it asks the model.
    std::ofstream(r.repo.root() / ".mcp.json")
        << std::format(R"({{"mcpServers":{{"fake":{{"command":"{}"}}}}}})", LOL_E2E_FAKE_MCP);
    const auto busy = locked(r);
    CHECK(stop_in_the_copies(r) < 4s); // of the eight that the copies take
}
