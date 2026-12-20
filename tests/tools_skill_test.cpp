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
    CHECK(r.content == "unknown skill verfy; available: root-cause, verify, feature, init, planx");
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

TEST_CASE("skill: a built-in command loads as a skill, its args filled", "[tools][skill]") {
    // Owner, 2026-12-20: "use planx to do X" loads planx as a skill.
    lol::test::ToolHarness h;
    lol::test::FakeSkills skills;
    skills.add("verify", "body");
    h.services.skills = &skills;
    auto r = h.call(lol::tools::skill_tool(), json::object{{"name", "planx"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("# /planx"));
    CHECK(r.content.find("{{args}}") == std::string::npos);
    // The rest of the line is the goal.
    r = h.call(lol::tools::skill_tool(), json::object{{"name", "planx ship the v2 api"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.find("## Goal\nship the v2 api\n") != std::string::npos);
    // No index loaded: the built-in commands still load.
    h.services.skills = nullptr;
    CHECK_FALSE(h.call(lol::tools::skill_tool(), json::object{{"name", "feature"}}).is_error);
    // An unknown name lists them beside the skills.
    h.services.skills = &skills;
    r = h.call(lol::tools::skill_tool(), json::object{{"name", "nope"}});
    CHECK(r.content == "unknown skill nope; available: verify, feature, init, planx");
    // A skill of that name wins over the built-in command.
    skills.add("planx", "the repo's own planx skill");
    CHECK(h.call(lol::tools::skill_tool(), json::object{{"name", "planx"}}).content ==
          "the repo's own planx skill");
}
