// What ↑ reaches in a later lol: the lines entered in one repository, newest first.
#include "lol/store/db.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/typed.hpp"

#include "support/store_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::store;
using lol::store::test::FakeClock;
using lol::store::test::TempDir;
using V = std::vector<std::string>;

namespace {

std::int64_t session_in(Db& db, std::string_view repo) {
    return sessions::create(
               db, {.cwd = std::string{repo}, .repo_root = std::string{repo}}, FakeClock{}.at())
        .value()
        .id;
}

} // namespace

TEST_CASE("typed: a line of a session that is gone is refused", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    CHECK_FALSE(typed::add(db, 7, "/r", "x"));
    CHECK(typed::lines(db, "/r").value().empty());
}

TEST_CASE("typed: the lines of a repository, newest first, each once", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    const auto first = session_in(db, "/r");
    const auto second = session_in(db, "/r");
    const auto other = session_in(db, "/r2");
    const auto tree = session_in(db, "/r/.claude/worktrees/fix");
    REQUIRE(typed::add(db, first, "/r", "a"));
    REQUIRE(typed::add(db, second, "/r", "b"));
    REQUIRE(typed::add(db, other, "/r2", "elsewhere"));
    REQUIRE(typed::add(db, first, "/r", "a"));
    const auto mine = typed::add(db, tree, "/r", "c");
    REQUIRE(mine);
    CHECK(typed::lines(db, "/r").value() == V{"c", "a", "b"});
    CHECK(typed::lines(db, "/r2").value() == V{"elsewhere"});
    CHECK(typed::lines(db, "/r3").value().empty());
    // A process has its own lines already, and only those: another window's may be newer.
    REQUIRE(typed::add(db, second, "/r", "d"));
    CHECK(typed::lines(db, "/r", std::array{*mine}).value() == V{"d", "a", "b"});

    // A line goes with its session.
    REQUIRE(sessions::remove(db, first));
    CHECK(typed::lines(db, "/r").value() == V{"d", "c", "b"});
}

TEST_CASE("typed: large pastes do not hide the short line before them", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    const auto id = session_in(db, "/r");
    const auto paste = [](char c) { return std::string(std::size_t{200} << 10U, c); };
    REQUIRE(typed::add(db, id, "/r", "/status"));
    SECTION("the same one again and again") {
        for (int i = 0; i < 22; ++i) {
            REQUIRE(typed::add(db, id, "/r", paste('x')));
        }
        CHECK(typed::lines(db, "/r").value() == V{paste('x'), "/status"});
    }
    SECTION("more of them than there is room for") {
        for (char c = 'a'; c < 'a' + 22; ++c) {
            REQUIRE(typed::add(db, id, "/r", paste(c)));
        }
        const auto lines = typed::lines(db, "/r").value();
        CHECK(lines.size() == typed::kBytes / paste('x').size() + 1);
        CHECK(lines.back() == "/status");
    }
    SECTION("only so much is read to find it") {
        for (std::size_t i = 0; i < typed::kRead / paste('x').size() + 1; ++i) {
            REQUIRE(typed::add(db, id, "/r", paste('x')));
        }
        CHECK(typed::lines(db, "/r").value() == V{paste('x')});
    }
}

TEST_CASE("typed: only as many lines, and as much text, as the prompt takes", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    const auto id = session_in(db, "/r");
    {
        auto txn = Txn::begin(db).value();
        for (int i = 0; i < 1'000; ++i) {
            REQUIRE(typed::add(db, id, "/r", std::format("line {}", i)));
        }
        REQUIRE(txn.commit());
    }
    const auto lines = typed::lines(db, "/r").value();
    REQUIRE(lines.size() == typed::kLines);
    CHECK(lines.front() == "line 999");
    CHECK(lines.back() == "line 800");
    for (char c = 'a'; c <= 'f'; ++c) {
        REQUIRE(typed::add(db, id, "/r", std::string(std::size_t{1} << 20U, c)));
    }
    CHECK(typed::lines(db, "/r").value().size() == 4);
}

TEST_CASE("typed: the lines of one session, as far as they have room", "[store]") {
    const TempDir dir;
    auto db = Db::open(dir.path() / "lol.db").value();
    const auto mine = session_in(db, "/r");
    const auto other = session_in(db, "/r");
    for (const auto* line : {"one", "two", "three"}) {
        REQUIRE(typed::add(db, mine, "/r", line));
        REQUIRE(typed::add(db, other, "/r", "not mine"));
    }
    CHECK(typed::of_session(db, mine, 100).value() == V{"one", "two", "three"});
    CHECK(typed::of_session(db, mine, 7).value() == V{"one", "two"});
    CHECK(typed::of_session(db, 99, 100).value().empty());
}
