#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/undo.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_small_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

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
    snaps.next = std::vector<std::filesystem::path>{a};
    h.services.snapshots = &snaps;
    h.agent.files.record(a, "edited", lol::tools::FileOp::write);
    const auto r = h.call(lol::tools::undo_tool(), json::object{{"steps", 2}});
    REQUIRE_FALSE(r.is_error);
    CHECK(snaps.calls == std::vector<int>{2});
    CHECK(r.content == "restored 1 files:\n- " + a.string());
    CHECK_FALSE(h.agent.files.seen(a));
}

TEST_CASE("undo: default is one step", "[tools][undo]") {
    lol::test::ToolHarness h;
    lol::test::FakeSnapshots snaps;
    snaps.next = std::vector<std::filesystem::path>{};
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
        REQUIRE(snaps.before_write(
            agent, step, path, old ? std::optional<std::string_view>{*old} : std::nullopt));
        put(dir, rel, text);
    }
};

} // namespace

TEST_CASE("snapshots: a step goes back whole, to before its first write", "[tools][undo]") {
    Store s;
    put(s.dir, "a", "one");
    s.write("main", 1, "a", "two");
    s.write("main", 2, "a", "three");
    s.write("main", 2, "a", "four");
    s.write("main", 2, "new/b", "made");
    CHECK(s.snaps.restore(1, "main") == Paths{s.dir / "a", s.dir / "new/b"});
    CHECK(slurp(s.dir, "a") == "two");
    CHECK_FALSE(std::filesystem::exists(s.dir / "new/b"));
    CHECK(s.snaps.restore(5, "main") == Paths{s.dir / "a"});
    CHECK(slurp(s.dir, "a") == "one");
    CHECK(s.snaps.restore(1, "main") == Paths{});
}

TEST_CASE("snapshots: an agent undoes its own steps, the user anyone's", "[tools][undo]") {
    Store s;
    s.write("worker:a", 1, "a", "by a");
    s.write("worker:b", 1, "b", "by b");
    CHECK(s.snaps.restore(1, "worker:a") == Paths{s.dir / "a"});
    CHECK(slurp(s.dir, "b") == "by b");
    CHECK(s.snaps.restore(1, "") == Paths{s.dir / "b"});
}

TEST_CASE("snapshots: a later process undoes what an earlier one did, mode included",
          "[tools][undo]") {
    Store s;
    const auto path = put(s.dir, "run.sh", "old");
    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    s.write("main", 1, "run.sh", "new");
    std::filesystem::permissions(
        path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    put(s.dir, "snap/9.json", "{cut by a cra"); // ignored

    lol::tools::FileSnapshots later{s.dir.path() / "snap", s.locks};
    // Its first step has the number of the earlier one's, and is another step.
    REQUIRE(later.before_write("main", 1, path, "new"));
    put(s.dir, "run.sh", "newer");
    CHECK(later.restore(1, "main") == Paths{path});
    CHECK(slurp(s.dir, "run.sh") == "new");
    CHECK(later.restore(1, "main") == Paths{path});
    CHECK(slurp(s.dir, "run.sh") == "old");
    CHECK(std::filesystem::status(path).permissions() == std::filesystem::perms::owner_all);
    CHECK(std::filesystem::status(s.dir.path() / "snap").permissions() ==
          std::filesystem::perms::owner_all);
}
