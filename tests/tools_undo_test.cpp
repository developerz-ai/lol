#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/undo.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_small_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <barrier>
#include <string>
#include <thread>
#include <utility>

namespace json = boost::json;

TEST_CASE("undo: no snapshot store is an error", "[tools][undo]") {
    lol::test::ToolHarness h;
    const auto r = h.call(lol::tools::undo_tool(), json::object{});
    CHECK(r.is_error);
    CHECK(r.content.find("not available") != std::string::npos);
}

TEST_CASE("undo: steps below 1 are refused before touching the store", "[tools][undo]") {
    lol::test::ToolHarness h;
    lol::test::FakeSnapshots snaps;
    h.services.snapshots = &snaps;
    const auto r = h.call(lol::tools::undo_tool(), json::object{{"steps", 0}});
    CHECK(r.is_error);
    CHECK(snaps.calls.empty());
}

TEST_CASE("undo: steps past INT_MAX are refused before touching the store", "[tools][undo]") {
    lol::test::ToolHarness h;
    lol::test::FakeSnapshots snaps;
    h.services.snapshots = &snaps;
    const auto r =
        h.call(lol::tools::undo_tool(), json::object{{"steps", std::int64_t{4294967297}}});
    CHECK(r.is_error);
    CHECK(r.content.find("between 1 and") != std::string::npos);
    CHECK(snaps.calls.empty());
}

TEST_CASE("undo: a store failure is reported, never swallowed", "[tools][undo]") {
    lol::test::ToolHarness h;
    lol::test::FakeSnapshots snaps;
    snaps.next = std::unexpected(std::string("no earlier snapshot"));
    h.services.snapshots = &snaps;
    const auto r = h.call(lol::tools::undo_tool(), json::object{});
    CHECK(r.is_error);
    CHECK(r.content == "undo failed: no earlier snapshot");
}

TEST_CASE("undo: restores, lists the files and makes the agent re-read them", "[tools][undo]") {
    lol::test::ToolHarness h;
    lol::test::FakeSnapshots snaps;
    const auto a = put(h.dir, "a.txt", "restored");
    snaps.next = lol::tools::Restored{.files = {a}, .ran_commands = true};
    h.services.snapshots = &snaps;
    h.agent.files.record(a, "edited", lol::tools::FileOp::write);
    const auto r = h.call(lol::tools::undo_tool(), json::object{{"steps", 2}});
    REQUIRE_FALSE(r.is_error);
    CHECK(snaps.calls == std::vector<int>{2});
    CHECK(r.content == "restored " + a.string() + "\n" + std::string(lol::tools::kCommandsStay));
    CHECK_FALSE(h.agent.files.seen(a));
}

TEST_CASE("undo: default is one step", "[tools][undo]") {
    lol::test::ToolHarness h;
    lol::test::FakeSnapshots snaps;
    snaps.next = lol::tools::Restored{};
    h.services.snapshots = &snaps;
    const auto r = h.call(lol::tools::undo_tool(), json::object{});
    CHECK_FALSE(r.is_error);
    CHECK(snaps.calls == std::vector<int>{1});
}

// ---- FileSnapshots -------------------------------------------------------------------------

namespace {

using Paths = std::vector<std::filesystem::path>;

struct Store {
    lol::test::TempDir dir;
    lol::tools::PathLocks locks;
    lol::tools::FileSnapshots snaps{dir.path() / "snap", locks};

    // `agent` writes `text` in its step `step`, as the edit tools do.
    void write(std::string_view agent, std::uint64_t step, std::string_view rel, std::string text) {
        const auto path = dir.path() / rel;
        const auto old = lol::tools::read_file(path);
        const auto record = snaps.before_write(
            agent, step, path, old ? std::optional<std::string_view>{*old} : std::nullopt);
        REQUIRE(record);
        put(dir, rel, text);
        REQUIRE(snaps.written(*record, text));
    }
};

Paths undone(lol::tools::FileSnapshots& snaps, int steps, std::string_view agent) {
    auto restored = snaps.restore(steps, agent);
    INFO(restored.error_or(""));
    REQUIRE(restored);
    auto all = std::move(restored->files);
    for (const auto* more : {&restored->removed, &restored->gone, &restored->unchanged}) {
        all.insert(all.end(), more->begin(), more->end());
    }
    std::ranges::sort(all);
    return all;
}

} // namespace

TEST_CASE("snapshots: a step goes back whole, to before its first write", "[tools][undo]") {
    Store s;
    put(s.dir, "a", "one");
    s.write("main", 1, "a", "two");
    s.write("main", 2, "a", "three");
    s.write("main", 2, "a", "four");
    s.write("main", 2, "new/b", "made");
    CHECK(undone(s.snaps, 1, "main") == Paths{s.dir / "a", s.dir / "new/b"});
    CHECK(slurp(s.dir, "a") == "two");
    CHECK_FALSE(std::filesystem::exists(s.dir / "new/b"));
    CHECK(undone(s.snaps, 5, "main") == Paths{s.dir / "a"});
    CHECK(slurp(s.dir, "a") == "one");
    CHECK(undone(s.snaps, 1, "main") == Paths{});
}

TEST_CASE("snapshots: an agent undoes its own steps, the user anyone's", "[tools][undo]") {
    Store s;
    s.write("worker:a", 1, "a", "by a");
    s.write("worker:b", 1, "b", "by b");
    CHECK(undone(s.snaps, 1, "worker:a") == Paths{s.dir / "a"});
    CHECK(slurp(s.dir, "b") == "by b");
    CHECK(undone(s.snaps, 1, "") == Paths{s.dir / "b"});
}

TEST_CASE("snapshots: a later process undoes what an earlier one did, mode included",
          "[tools][undo]") {
    Store s;
    const auto path = put(s.dir, "run.sh", "old");
    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    s.write("main", 1, "run.sh", "new");
    std::filesystem::permissions(
        path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);

    lol::tools::FileSnapshots later{s.dir.path() / "snap", s.locks};
    // Its first step has the number of the earlier one's, and is another step.
    const auto record = later.before_write("main", 1, path, "new");
    REQUIRE(record);
    put(s.dir, "run.sh", "newer");
    REQUIRE(later.written(*record, "newer"));
    CHECK(undone(later, 1, "main") == Paths{path});
    CHECK(slurp(s.dir, "run.sh") == "new");
    CHECK(undone(later, 1, "main") == Paths{path});
    CHECK(slurp(s.dir, "run.sh") == "old");
    CHECK(std::filesystem::status(path).permissions() == std::filesystem::perms::owner_all);
    CHECK(std::filesystem::status(s.dir.path() / "snap").permissions() ==
          std::filesystem::perms::owner_all);
}

TEST_CASE("snapshots: what changed after lol's edit is never undone over", "[tools][undo]") {
    Store s;
    put(s.dir, "a", "one");
    s.write("main", 1, "a", "two");
    s.write("main", 1, "made", "by lol");
    s.write("main", 1, "same", "untouched");

    SECTION("the user's edit") {
        put(s.dir, "a", "two, and the user's line");
    }
    SECTION("what the user added to a file lol created") {
        put(s.dir, "made", "by lol, and the user's notes");
    }
    SECTION("a file deleted since") {
        std::filesystem::remove(s.dir / "a");
    }
    const auto a = slurp(s.dir, "a");
    const auto made = slurp(s.dir, "made");
    const auto undone = s.snaps.restore(1, "main");
    REQUIRE_FALSE(undone);
    CHECK(undone.error().contains("nothing was undone"));
    CHECK(undone.error().contains((s.dir / (a == "two" ? "made" : "a")).string()));
    CHECK_FALSE(undone.error().contains((s.dir / "same").string()));
    // One changed file stops the whole step.
    CHECK(slurp(s.dir, "a") == a);
    CHECK(slurp(s.dir, "made") == made);
    CHECK(slurp(s.dir, "same") == "untouched");
    // Put back as lol left it, the step undoes.
    put(s.dir, "a", "two");
    put(s.dir, "made", "by lol");
    CHECK(s.snaps.restore(1, "main").has_value());
    CHECK(slurp(s.dir, "a") == "one");
    CHECK_FALSE(std::filesystem::exists(s.dir / "made"));
}

TEST_CASE("snapshots: an agent cannot take back another one's later edit of the file",
          "[tools][undo]") {
    Store s;
    put(s.dir, "f", "base");
    s.write("worker:a", 1, "f", "base a");
    s.write("worker:b", 1, "f", "base a b");
    CHECK_FALSE(s.snaps.restore(1, "worker:a"));
    CHECK(slurp(s.dir, "f") == "base a b");
    CHECK(s.snaps.restore(1, "worker:b").has_value());
    CHECK(s.snaps.restore(1, "worker:a").has_value());
    CHECK(slurp(s.dir, "f") == "base");
}

TEST_CASE("snapshots: a change between two writes of one step is not lost either",
          "[tools][undo]") {
    Store s;
    put(s.dir, "f", "one");
    s.write("main", 1, "f", "two");
    put(s.dir, "f", "two, by a command");
    s.write("main", 1, "f", "three");
    CHECK_FALSE(s.snaps.restore(1, "main"));
    CHECK(slurp(s.dir, "f") == "three");
}

TEST_CASE("snapshots: a step with a record nobody can read is not undone in part",
          "[tools][undo]") {
    Store s;
    s.write("main", 1, "older", "1");
    s.write("main", 2, "a", "2");
    s.write("main", 2, "b", "2");
    const auto record = put(s.dir, "snap/2.json", "{damaged");
    {
        lol::tools::FileSnapshots later{s.dir.path() / "snap", s.locks};
        const auto refused = later.restore(1, "main");
        REQUIRE_FALSE(refused);
        CHECK(refused.error().contains(record.string()));
        CHECK(slurp(s.dir, "b") == "2");
    }
    std::filesystem::remove(record);
    lol::tools::FileSnapshots later{s.dir.path() / "snap", s.locks};
    CHECK(undone(later, 1, "main") == Paths{s.dir / "b"});
    CHECK(undone(later, 1, "main") == Paths{s.dir / "older"});
}

TEST_CASE("snapshots: several steps on one file undo together, also after a resume",
          "[tools][undo]") {
    Store s;
    put(s.dir, "f", "0");
    for (const auto* text : {"1", "2", "3"}) {
        s.write("main", static_cast<std::uint64_t>(*text - '0'), "f", text);
    }
    lol::tools::FileSnapshots later{s.dir.path() / "snap", s.locks};
    CHECK(later.restore(2, "main").has_value());
    CHECK(slurp(s.dir, "f") == "1");
    CHECK(later.restore(1, "main").has_value());
    CHECK(slurp(s.dir, "f") == "0");
}

TEST_CASE("snapshots: a step lol died in the middle of cannot be checked", "[tools][undo]") {
    Store s;
    const auto path = put(s.dir, "f", "one");
    REQUIRE(s.snaps.before_write("main", 1, path, "one"));
    SECTION("before the write there is nothing to lose") {
        CHECK(s.snaps.restore(1, "main").has_value());
        CHECK(slurp(s.dir, "f") == "one");
    }
    SECTION("after it, nobody knows whose bytes these are") {
        put(s.dir, "f", "two");
        CHECK_FALSE(s.snaps.restore(1, "main"));
        CHECK(slurp(s.dir, "f") == "two");
    }
    SECTION("nor who deleted it") {
        std::filesystem::remove(path);
        CHECK_FALSE(s.snaps.restore(1, "main"));
        CHECK_FALSE(std::filesystem::exists(path));
    }
}

TEST_CASE("snapshots: a step that also ran bash says so, before or after the edit",
          "[tools][undo]") {
    for (const bool before : {true, false}) {
        Store s;
        put(s.dir, "f", "one");
        s.write("main", 1, "f", "two");
        if (before) {
            s.snaps.ran_command("main", 2);
        }
        s.write("main", 2, "f", "three");
        if (!before) {
            s.snaps.ran_command("main", 2);
        }
        lol::tools::FileSnapshots later{s.dir.path() / "snap", s.locks};
        const auto newest = later.restore(1, "main");
        REQUIRE(newest);
        CHECK(newest->ran_commands);
        const auto older = later.restore(1, "main");
        REQUIRE(older);
        CHECK(older->ran_commands); // the command ran after this step too
    }
}

TEST_CASE("snapshots: undo and an edit of the same file at once never deadlock",
          "[tools][undo][concurrency]") {
    constexpr int kRounds = 200;
    Store s;
    const auto path = put(s.dir, "f", "0");
    s.write("main", 1, "f", "1"); // so that every undo has an edit to take back
    std::barrier round{2};
    int edits = 0; // the editor's until it is joined
    std::jthread editor([&] {
        for (std::uint64_t step = 2; step < 2 + kRounds; ++step) {
            round.arrive_and_wait();
            const auto guard = s.locks.lock(path); // as edit holds it around its write
            const auto old = lol::tools::read_file(path);
            const auto text = std::to_string(step);
            const auto record = s.snaps.before_write("main", step, path, old.value_or(""));
            if (record && lol::tools::write_atomic(path, text)) {
                edits += s.snaps.written(*record, text).has_value() ? 1 : 0;
            }
        }
    });
    int undos = 0;
    for (int i = 0; i < kRounds; ++i) {
        round.arrive_and_wait();
        const auto restored = s.snaps.restore(1, "main");
        undos += restored && restored->files == Paths{path} ? 1 : 0;
    }
    editor.join();
    CHECK(edits == kRounds);
    CHECK(undos == kRounds); // under the file's lock, it is always as the last edit left it
    CHECK(undone(s.snaps, kRounds, "main") == Paths{path}); // the chain is whole
    CHECK(slurp(s.dir, "f") == "0");
}

TEST_CASE("snapshots: a step goes back whole though another agent's came in between",
          "[tools][undo]") {
    Store s;
    s.write("worker:a", 1, "one", "a");
    s.write("worker:b", 1, "two", "b");
    s.write("worker:a", 1, "three", "a");
    CHECK(undone(s.snaps, 1, "") == Paths{s.dir / "one", s.dir / "three"});
    CHECK(slurp(s.dir, "two") == "b");
    CHECK(undone(s.snaps, 1, "") == Paths{s.dir / "two"});
}

TEST_CASE("undo: an edit that could not be written leaves no step behind", "[tools][undo]") {
    lol::test::ToolHarness h;
    lol::tools::FileSnapshots snaps{h.dir.path() / "snap", h.locks};
    h.services.snapshots = &snaps;
    const auto good = put(h.dir, "good", "one");
    const auto bad = put(h.dir, "closed/bad", "one");
    h.agent.step = 1;
    h.agent.files.record(good, "one", lol::tools::FileOp::read);
    h.agent.files.record(bad, "one", lol::tools::FileOp::read);
    REQUIRE_FALSE(
        h.call(lol::tools::write_tool(), json::object{{"path", good.string()}, {"content", "two"}})
            .is_error);
    h.agent.step = 2;
    // A second link: write refuses it after the snapshot, whoever runs the test (root too).
    std::filesystem::create_hard_link(bad, h.dir / "closed/link");
    REQUIRE(
        h.call(lol::tools::write_tool(), json::object{{"path", bad.string()}, {"content", "two"}})
            .is_error);
    CHECK(undone(snaps, 1, "main") == Paths{good});
    CHECK(slurp(h.dir, "good") == "one");
    CHECK(slurp(h.dir, "closed/bad") == "one");
}

TEST_CASE("snapshots: a failed second write of a step keeps its first", "[tools][undo]") {
    Store s;
    const auto path = put(s.dir, "f", "one");
    s.write("main", 1, "f", "two");
    const auto again = s.snaps.before_write("main", 1, path, "two");
    REQUIRE(again);
    s.snaps.not_written(*again);
    CHECK(undone(s.snaps, 1, "main") == Paths{path});
    CHECK(slurp(s.dir, "f") == "one");
}

TEST_CASE("snapshots: a write that failed after the file changed stays on record",
          "[tools][undo]") {
    Store s;
    const auto path = put(s.dir, "f", "one");
    const auto record = s.snaps.before_write("main", 1, path, "one");
    REQUIRE(record);
    put(s.dir, "f", "two");
    s.snaps.not_written(*record);
    CHECK_FALSE(s.snaps.restore(1, "main")); // refused, not "nothing to undo"
}

TEST_CASE("snapshots: the same bytes written back by another agent are still its step",
          "[tools][undo]") {
    Store s;
    put(s.dir, "f", "0");
    s.write("worker:a", 1, "f", "1");
    s.write("worker:b", 1, "f", "2");
    s.write("worker:b", 2, "f", "1");
    s.write("worker:a", 1, "f", "3");
    CHECK(undone(s.snaps, 3, "") == Paths{s.dir / "f"});
    CHECK(slurp(s.dir, "f") == "0");
}

TEST_CASE("snapshots: a link put where lol's new file was is the user's", "[tools][undo]") {
    Store s;
    s.write("main", 1, "new", "by lol");
    const auto path = s.dir / "new";
    std::filesystem::remove(path);
    std::filesystem::create_symlink(s.dir / "not-there-yet", path);
    CHECK(s.snaps.restore(1, "main").has_value()); // there is nothing of lol's left to remove
    CHECK(std::filesystem::is_symlink(path));
}

TEST_CASE("snapshots: an undo that fails halfway puts everything back, and can be repeated",
          "[tools][undo]") {
    Store s;
    const auto first = put(s.dir, "sub/first", "one");
    s.write("main", 1, "sub/first", "two");
    s.write("main", 1, "made", "by lol");
    s.write("main", 1, "last", "by lol too");
    // Its restore is the last one, and write_atomic refuses a second link, also as root.
    std::filesystem::create_hard_link(first, s.dir / "sub/link");
    const auto failed = s.snaps.restore(1, "main");
    REQUIRE_FALSE(failed);
    CHECK(failed.error().starts_with("nothing was undone"));
    CHECK_FALSE(failed.error().contains("could not be left"));
    CHECK(slurp(s.dir, "sub/first") == "two");
    CHECK(slurp(s.dir, "made") == "by lol");
    CHECK(slurp(s.dir, "last") == "by lol too");

    std::filesystem::remove(s.dir / "sub/link");
    CHECK(undone(s.snaps, 1, "main") == Paths{s.dir / "last", s.dir / "made", first});
    CHECK(slurp(s.dir, "sub/first") == "one");
    CHECK_FALSE(std::filesystem::exists(s.dir / "made"));
}

TEST_CASE("snapshots: undo says what it did to each file, and what was there before it",
          "[tools][undo]") {
    Store s;
    for (const auto* name : {"edited", "reverted"}) {
        put(s.dir, name, "before");
    }
    for (const auto* name : {"edited", "reverted", "made", "deleted"}) {
        s.write("main", 1, name, "by lol");
    }
    // In its next step lol runs `git restore reverted; rm deleted`.
    s.snaps.ran_command("main", 2);
    put(s.dir, "reverted", "before");
    std::filesystem::remove(s.dir / "deleted");
    const auto untouched = std::filesystem::last_write_time(s.dir / "reverted");

    const auto restored = s.snaps.restore(1, "");
    REQUIRE(restored);
    CHECK(restored->files == Paths{s.dir / "edited"});
    CHECK(restored->removed == Paths{s.dir / "made"});
    CHECK(restored->unchanged == Paths{s.dir / "reverted"});
    CHECK(restored->gone == Paths{s.dir / "deleted"});
    CHECK(restored->ran_commands);
    CHECK(std::filesystem::last_write_time(s.dir / "reverted") == untouched);
    CHECK(lol::tools::undo_lines(*restored) ==
          std::vector<std::string>{
              "restored " + (s.dir / "edited").string(),
              "removed " + (s.dir / "made").string() + " (lol had created it)",
              "nothing to undo, already gone: " + (s.dir / "deleted").string() +
                  " (lol had created it)",
              "nothing to undo, already as before lol's edit: " + (s.dir / "reverted").string(),
              std::string(lol::tools::kCommandsStay)});
}

TEST_CASE("snapshots: a refusal says so when a command may have done it", "[tools][undo]") {
    Store s;
    put(s.dir, "f", "before");
    s.write("main", 1, "f", "by lol");
    s.snaps.ran_command("worker:a", 7); // anyone's
    std::filesystem::remove(s.dir / "f");
    lol::tools::FileSnapshots later{s.dir.path() / "snap", s.locks};
    for (auto* snaps : {&s.snaps, &later}) {
        const auto refused = snaps->restore(1, "");
        REQUIRE_FALSE(refused);
        CHECK(refused.error().contains("f: deleted since"));
        CHECK(refused.error().contains(lol::tools::kCommandsStay));
    }
}

TEST_CASE("snapshots: an edit after the last command has nothing to say about it",
          "[tools][undo]") {
    Store s;
    s.snaps.ran_command("main", 1);
    s.write("main", 2, "f", "by lol");
    const auto restored = s.snaps.restore(1, "");
    REQUIRE(restored);
    CHECK_FALSE(restored->ran_commands);
}
