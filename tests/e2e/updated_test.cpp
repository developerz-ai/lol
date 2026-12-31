// A lol that is still open after another one was put in its place and has migrated lol.db (decision
// 032): it goes on, opens no other session, and says what does.
#include "lol/app/worktree_git.hpp"
#include "lol/store/db.hpp"

#include "../../src/lol/os/fd.hpp"
#include "support/repl.hpp"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <SQLiteCpp/Column.h>
#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <boost/json/parse.hpp>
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

// Who reads along gets each line whole, however wide the terminal is.
std::filesystem::path events_of(const LolWorld& world) {
    return world.home() / "link" / "events.jsonl";
}

void link(Repl& repl) {
    repl.world().set("LOL_LINK=" + events_of(repl.world()).parent_path().string());
}

// What lol says to `command`, a line that no model gets.
std::string answer(Repl& repl, std::string_view command) {
    const auto notices = [&] {
        std::vector<std::string> out;
        std::ifstream in(events_of(repl.world()));
        for (std::string line; std::getline(in, line) && !in.eof();) { // its last may be unfinished
            const auto event = boost::json::parse(line);
            if (event.at("t").as_string() == "notice") {
                out.emplace_back(event.at("text").as_string());
            }
        }
        return out;
    };
    const auto before = notices().size();
    repl.type(command);
    REQUIRE(repl.reads_until(60s, [&] { return notices().size() > before; }));
    return notices().back();
}

ScriptedModel answers_three() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{report("one")}}, {Say{report("two")}}, {Say{report("three")}}});
    model.judge({ScriptedModel::met()});
    return model;
}

} // namespace

TEST_CASE("e2e: after an update, /clear and /resume name the way on, and the session goes on",
          "[e2e]") {
    Repl repl{answers_three()};
    const auto exe = repl.world().own_binary();
    link(repl);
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

    // `lol` on this PATH is none, or another one: the one that is newer has a path, as a shell
    // takes it (a build of one's own is in `debug@<seat>`).
    const auto way = lol::app::worktrees::shell_word(exe.string());
    CHECK(
        answer(repl, "/clear")
            .ends_with(std::format("(fix: lol is 99.0.0 now: /exit, then {0}; this session goes on "
                                   "with {0} --resume=id:2)",
                                   way)));
    CHECK(
        answer(repl, "/resume 1")
            .ends_with(std::format("(fix: lol is 99.0.0 now: /exit, then {} --resume=id:1)", way)));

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

TEST_CASE("e2e: the way on after an update keeps the worktree, and works", "[e2e]") {
    Repl repl{answers_three()};
    const auto exe = repl.world().own_binary();
    repl.world().path_first(exe.parent_path());
    link(repl);
    repl.start({"-w", "feat"});
    put_in_place(exe, "99.0.0");
    migrate_ahead(repl.world());
    // One without a line is no session to go back to: lol deletes it as it leaves.
    CHECK(answer(repl, "/clear").ends_with("(fix: lol is 99.0.0 now: /exit, then lol -w feat)"));
    repl.mark();
    repl.type("FIRST-LINE");
    REQUIRE(repl.done());
    CHECK(answer(repl, "/clear")
              .ends_with("(fix: lol is 99.0.0 now: /exit, then lol -w feat; this session goes on "
                         "with lol --resume=id:1 -w feat)"));
    CHECK(repl.quit());

    // What was named, by a lol that knows this lol.db; without -w it is another project's session.
    raw_db(repl.world())
        .exec(std::format("PRAGMA user_version = {}", lol::store::schema_version()));
    std::filesystem::remove(exe);
    std::filesystem::create_hard_link(lol_binary(), exe);
    const auto lost = repl.world().run(repl.root(), {"--resume=id:1", "-p", "SECOND-LINE"});
    REQUIRE(lost.has_value());
    CHECK(lost->exit.code == 2);
    const auto on =
        repl.world().run(repl.root(), {"--resume=id:1", "-w", "feat", "-p", "SECOND-LINE"});
    REQUIRE(on.has_value());
    INFO(show(*on));
    CHECK(on->exit.code == 0);
}

TEST_CASE("e2e: an update that nobody typed ends after its time, though nobody watches it",
          "[e2e]") {
    // A proxy that takes the connection and never says a word.
    const lol::os::Fd listener{::socket(AF_INET, SOCK_STREAM, 0)};
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    auto* const any = reinterpret_cast<sockaddr*>(&address); // NOLINT: the sockets API
    REQUIRE(::bind(listener.get(), any, size) == 0);
    REQUIRE(::listen(listener.get(), 8) == 0);
    REQUIRE(::getsockname(listener.get(), any, &size) == 0);
    LolWorld world{"http://127.0.0.1:9"};
    world.set(std::format("HTTPS_PROXY=http://127.0.0.1:{}", ntohs(address.sin_port)));
    const TempDir here{"update"};
    world.set("LOL_UPDATE_UNASKED=1");
    const auto ended = world.run(here.path(), {"update"});
    REQUIRE(ended.has_value());
    INFO(show(*ended));
    CHECK(ended->exit.signal == SIGALRM);

    for (const auto* unreadable : {"yes", "0", "-1", "1s"}) {
        world.set(std::format("LOL_UPDATE_UNASKED={}", unreadable));
        const auto refused = world.run(here.path(), {"update"});
        REQUIRE(refused.has_value());
        INFO(show(*refused));
        CHECK(refused->exit.code == 2);
        CHECK(refused->err.contains("LOL_UPDATE_UNASKED is for lol itself"));
    }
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
