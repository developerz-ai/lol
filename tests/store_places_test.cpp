// A checkout that was renamed or moved keeps its sessions and typed lines; in doubt nobody's move.
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/places.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/typed.hpp"

#include "support/store_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

using namespace lol::store;
using lol::store::test::FakeClock;
using lol::store::test::make_repo;
using lol::store::test::TempDir;

namespace fs = std::filesystem;

namespace {

struct Fixture {
    TempDir dir;
    Paths paths = lol::store::test::paths_of(dir);
    Db db = Db::open(paths.db()).value();
    fs::path work = dir.path() / "work";
    fs::path shop = make_repo(work / "shop");

    Fixture() { REQUIRE(places::note(db, shop.string())); }

    std::int64_t session_in(const fs::path& repo) {
        const auto at = FakeClock{}.at();
        const auto id =
            sessions::create(db, {.cwd = (repo / "src").string(), .repo_root = repo.string()}, at)
                .value()
                .id;
        REQUIRE(messages::append(db, id, {.role = "user", .content_json = "{}"}, at));
        REQUIRE(typed::add(db, id, repo.string(), "a line of " + repo.filename().string()));
        return id;
    }

    std::optional<std::string> adopt(const fs::path& scope) {
        return places::adopt(db, scope.string(), paths.locks()).value();
    }

    std::size_t sessions_at(const fs::path& scope) {
        return sessions::latest(db, scope.string()).value().size();
    }
};

} // namespace

TEST_CASE("places: a renamed checkout has its sessions, typed lines and worktrees", "[store]") {
    Fixture f;
    const auto id = f.session_in(f.shop);
    const auto tree = f.session_in(f.shop / ".claude" / "worktrees" / "x");
    const auto neighbour = make_repo(f.work / "shop-2");
    const auto other = f.session_in(neighbour);
    const auto renamed = f.work / "api";
    fs::rename(f.shop, renamed);

    CHECK(f.adopt(renamed) == f.shop.string());
    const auto moved = sessions::get(f.db, id).value();
    CHECK(moved.scope == renamed.string());
    CHECK(moved.repo_root == renamed.string());
    CHECK(moved.cwd == (f.shop / "src").string()); // for the model: where its paths pointed
    CHECK(sessions::get(f.db, tree).value().scope ==
          (renamed / ".claude" / "worktrees" / "x").string());
    CHECK(sessions::get(f.db, other).value().scope == neighbour.string());
    CHECK(typed::lines(f.db, renamed.string()).value() ==
          std::vector<std::string>{"a line of shop"});
    CHECK(f.adopt(renamed) == std::nullopt); // once
    CHECK(f.sessions_at(renamed) == 1);
}

TEST_CASE("places: a directory outside a repo is known as well", "[store]") {
    Fixture f;
    const auto notes = f.work / "notes";
    fs::create_directories(notes);
    REQUIRE(places::note(f.db, notes.string()));
    (void)f.session_in(notes);
    fs::rename(notes, f.work / "diary");
    CHECK(f.adopt(f.work / "diary") == notes.string());
}

TEST_CASE("places: in doubt no session moves", "[store]") {
    Fixture f;
    (void)f.session_in(f.shop);
    const auto renamed = f.work / "api";

    SECTION("another repository, with no history here") {
        CHECK(f.adopt(make_repo(f.work / "new")) == std::nullopt);
    }
    SECTION("a copy, the first one still there") {
        fs::copy(f.shop, renamed, fs::copy_options::recursive);
        CHECK(f.adopt(renamed) == std::nullopt);
    }
    SECTION("a new clone where the old one was") {
        fs::remove_all(f.shop);
        CHECK(f.adopt(make_repo(renamed)) == std::nullopt);
    }
    SECTION("the old path is there again") {
        fs::rename(f.shop, renamed);
        fs::create_directories(f.shop);
        CHECK(f.adopt(renamed) == std::nullopt);
    }
    SECTION("two names it had") {
        const auto is = kv::get(f.db, "place:" + f.shop.string()).value().value_or("");
        REQUIRE(kv::set(f.db, "place:/elsewhere/shop", is));
        fs::rename(f.shop, renamed);
        CHECK(f.adopt(renamed) == std::nullopt);
    }
    CHECK(f.sessions_at(f.shop) == 1);
    CHECK(f.sessions_at(renamed) == 0);
}

TEST_CASE("places: a lol still open under the old name keeps its session, and the next start asks",
          "[store]") {
    Fixture f;
    const auto id = f.session_in(f.shop);
    const auto renamed = f.work / "api";
    auto window = std::optional{SessionLock::acquire(f.paths.locks(), id).value()};
    fs::rename(f.shop, renamed);
    CHECK(f.adopt(renamed) == std::nullopt);
    window.reset();
    CHECK(f.adopt(renamed) == f.shop.string());
}

TEST_CASE("places: the sessions of directories that are gone, newest first", "[store]") {
    Fixture f;
    (void)f.session_in(f.shop);
    CHECK(places::sessions_of_gone(f.db, 5).value().empty());
    const auto first = f.session_in(f.work / "gone-1");
    const auto second = f.session_in(f.work / "gone-2");
    REQUIRE(messages::append(f.db,
                             first,
                             {.role = "user", .content_json = "{}"},
                             FakeClock{}.at() + std::chrono::hours{1}));
    const auto found = places::sessions_of_gone(f.db, 5).value();
    REQUIRE(found.size() == 2);
    CHECK(found.at(0).id == first);
    CHECK(found.at(1).id == second);
    CHECK(places::sessions_of_gone(f.db, 1).value().size() == 1);

    const auto shop = f.shop.string();
    REQUIRE(places::move_session(f.db, first, shop, shop, shop));
    CHECK(f.sessions_at(f.shop) == 2);
    CHECK(typed::lines(f.db, shop).value() ==
          std::vector<std::string>{"a line of gone-1", "a line of shop"});
}
