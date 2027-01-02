// Where the work of a run is when the checkout the user looks at has none of it.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace lol::e2e;

TEST_CASE("e2e: a run in a worktree of its own names the other one it worked in too", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main(
        {{Call{"t0", "write", R"({"path":"tags.txt","content":"a\n"})"}},
         {Call{
             "t1",
             "bash",
             R"({"command":"git worktree add -q .claude/worktrees/x -b feat/x && echo a > .claude/worktrees/x/b.txt"})"}},
         {Say{report("Tag search is there")}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto ran = world.run(repo->root(), {"-w", "tags", "-p", "search by tag"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    CHECK(ran->out.contains("The work is in .claude/worktrees/tags on lol/tags: 1 file not "
                            "committed. This checkout has none of it."));
    CHECK(ran->out.contains("Nor of what is in .claude/worktrees/tags/.claude/worktrees/x on "
                            "feat/x: 1 file not committed."));
}

TEST_CASE("e2e: where the work is wraps between two words on the screen", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"t0", "write", R"({"path":"tags.txt","content":"a\n"})"}},
                {Say{report("Tag search is there")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    const std::string name = "search-by-tag-in-the-list-of-all-notes"; // the row ends inside `none`
    repl.start({"-w", name});
    repl.type("/goal search by tag");
    REQUIRE(repl.shows("The work is in .claude/worktrees/" + name));
    REQUIRE(repl.done());
    CHECK(repl.rows().contains("none of it."));
    CHECK(repl.quit());
}
