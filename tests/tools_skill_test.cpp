#include "lol/tools/builtin.hpp"
#include "lol/tools/services.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_small_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

namespace json = boost::json;

TEST_CASE("skill: no index loaded is an error, not a silent empty body", "[tools][skill]") {
    lol::test::ToolHarness h;
    const auto r = h.call(lol::tools::skill_tool(), json::object{{"name", "verify"}});
    CHECK(r.is_error);
    CHECK(r.content.find("no skills index") != std::string::npos);
}

TEST_CASE("skill: an unknown name lists what exists", "[tools][skill]") {
    lol::test::ToolHarness h;
    lol::test::FakeSkills skills;
    skills.add("verify", "body");
    skills.add("root-cause", "body");
    h.services.skills = &skills;
    const auto r = h.call(lol::tools::skill_tool(), json::object{{"name", "verfy"}});
    CHECK(r.is_error);
    CHECK(r.content == "unknown skill verfy; available: root-cause, verify");
}

TEST_CASE("skill: the body comes back with every {{scratch_dir}} filled", "[tools][skill]") {
    lol::test::ToolHarness h;
    lol::test::FakeSkills skills;
    skills.add("hygiene", "put logs in {{scratch_dir}}/logs and notes in {{scratch_dir}}");
    h.services.skills = &skills;
    const auto r = h.call(lol::tools::skill_tool(), json::object{{"name", "hygiene"}});
    REQUIRE_FALSE(r.is_error);
    const auto scratch = (h.dir.path() / "tmp" / "lol").string();
    CHECK(r.content == "put logs in " + scratch + "/logs and notes in " + scratch);
}

TEST_CASE("skill: a skill with a dir says where relative paths resolve", "[tools][skill]") {
    lol::test::ToolHarness h;
    lol::test::FakeSkills skills;
    skills.add("deploy", "run ./scripts/go.sh", "/repo/.claude/skills/deploy");
    h.services.skills = &skills;
    const auto r = h.call(lol::tools::skill_tool(), json::object{{"name", "deploy"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with(
        "[skill deploy: relative paths resolve against /repo/.claude/skills/deploy]"));
    CHECK(r.content.ends_with("run ./scripts/go.sh"));
}
