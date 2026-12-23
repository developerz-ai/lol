// A run that destroys the user's database, and what is left of it (decision 010, as amended).
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <SQLiteCpp/Database.h>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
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
