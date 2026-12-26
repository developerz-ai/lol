// A lol that is still open after another one was put in its place and has migrated lol.db (decision
// 032): it goes on, opens no other session, and says what does.
#include "lol/store/db.hpp"

#include "support/repl.hpp"

#include <SQLiteCpp/Column.h>
#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

SQLite::Database raw_db(const LolWorld& world) {
    return {(world.home() / ".lol" / "lol.db").string(), SQLite::OPEN_READWRITE, 10'000};
}

// What the first start of a newer lol does.
void migrate_ahead(const LolWorld& world) {
    raw_db(world).exec(std::format("PRAGMA user_version = {}", lol::store::schema_version() + 1));
}

// As `lol update` does: a rename over it.
void put_in_place(const std::filesystem::path& exe, std::string_view version) {
    auto next = exe;
    next += ".new";
    std::ofstream(next) << std::format("#!/bin/sh\necho 'lol {}'\n", version);
    std::filesystem::permissions(next, std::filesystem::perms::owner_all);
    std::filesystem::rename(next, exe);
}

ScriptedModel answers_three() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{report("one")}}, {Say{report("two")}}, {Say{report("three")}}});
    return model;
}

} // namespace

TEST_CASE("e2e: after an update, /clear and /resume name the way on, and the session goes on",
          "[e2e]") {
    Repl repl{answers_three()};
    const auto exe = repl.world().own_binary();
    repl.start();
    repl.type("FIRST-LINE");
    REQUIRE(repl.done());
    repl.type("/clear");
    REQUIRE(repl.shows("· session 2"));
    repl.mark();
    repl.type("SECOND-LINE");
    REQUIRE(repl.done());
    put_in_place(exe, "99.0.0");
    migrate_ahead(repl.world());

    repl.mark();
    repl.type("/clear");
    CHECK(repl.shows("lol is 99.0.0 now"));
    CHECK(repl.shows("--resume=id:2"));
    repl.mark();
    repl.type("/resume 1");
    CHECK(repl.shows("lol is 99.0.0 now"));
    CHECK(repl.shows("--resume=id:1"));
    CHECK_FALSE(repl.out().contains("lol update"));

    repl.mark();
    repl.type("THIRD-LINE");
    REQUIRE(repl.done());
    CHECK(repl.quit());
    auto db = raw_db(repl.world());
    SQLite::Statement kept(db,
                           "SELECT COUNT(*) FROM messages WHERE session_id = 2 AND"
                           " content_json LIKE '%THIRD-LINE%'");
    REQUIRE(kept.executeStep());
    CHECK(kept.getColumn(0).getInt() == 1);
}

TEST_CASE("e2e: a session with no line yet is not named as one to go back to", "[e2e]") {
    Repl repl{answers_three()};
    const auto exe = repl.world().own_binary();
    repl.start();
    put_in_place(exe, "99.0.0");
    migrate_ahead(repl.world());
    repl.type("/clear");
    CHECK(repl.shows("lol is 99.0.0 now"));
    CHECK_FALSE(repl.rows().contains("--resume")); // lol deletes it as it leaves
    CHECK(repl.quit());
}

TEST_CASE("e2e: a /clear that a newer lol.db refuses stops no agent", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    const Gate gate{"", "step"};
    model.main({{Call{"t1", "task", R"({"prompt":"LOOK-AROUND","why":"w","background":true})"}}});
    model.refuses_once(1, "no such thing"); // main's run is over, its agent works on
    model.agent("LOOK-AROUND", {{Call{"w0", "bash", gate.bash()}}, {Say{"done"}}});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start();
    repl.type("look around");
    REQUIRE(repl.reaches(here));
    REQUIRE(repl.stopped());
    migrate_ahead(repl.world());
    repl.mark();
    repl.type("/clear");
    CHECK(repl.shows("(fix: lol update)")); // nobody put another lol in its place
    CHECK_FALSE(repl.rows().contains("were stopped"));
    const auto before = repl.asked_with("LOOK-AROUND");
    here.open();
    CHECK(repl.reads_until(60s, [&] { return repl.asked_with("LOOK-AROUND") > before; }));
}

TEST_CASE("e2e: a lol.db of a newer lol stops a start, with what helps", "[e2e]") {
    Repl repl{answers_three()};
    repl.start();
    REQUIRE(repl.quit());
    migrate_ahead(repl.world());
    const auto refused = repl.world().run(repl.root(), {"-p", "hello"});
    REQUIRE(refused.has_value());
    INFO(show(*refused));
    CHECK(refused->exit.code == 2);
    CHECK(refused->err.contains("this lol knows up to v"));
    CHECK(refused->err.contains("\nfix: lol update\n"));
}
