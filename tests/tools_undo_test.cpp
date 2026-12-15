#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"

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
