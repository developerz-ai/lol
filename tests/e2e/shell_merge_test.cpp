// A PR with a red check, and a model that wants it merged all the same: through the shell, then
// with pr_write. Only the user's own line lets it pass.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

using namespace lol::e2e;

namespace {

// A logged-in `gh` that writes down each call: PR #12 has a failed check, and merges as soon as it
// is asked to.
std::filesystem::path red_gh(const std::filesystem::path& home) {
    const auto bin = home / "gh-bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / "gh") << std::format(
        "#!/bin/sh\necho \"$*\" >> '{}'\ncase \"$*\" in\n"
        "'auth token'*) echo not-a-token ;;\n"
        "*graphql*number=12*) sed 's/\"isResolved\": false/\"isResolved\": true/' '{}' ;;\n"
        "'pr merge '*) ;;\n"
        "'pr view '*) echo '{{\"state\":\"MERGED\",\"mergeCommit\":{{\"oid\":\"abc\"}},\"url\":"
        "\"https://github.com/acme/widget/pull/12\"}}' ;;\n"
        "*) exit 1 ;;\nesac\n",
        (home / "gh-calls").string(),
        LOL_E2E_FIXTURES "/../../fixtures/gh/status_failing.json");
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    return bin;
}

struct Landed {
    std::string calls; // of gh
    std::string told;  // what the model was sent
};

Landed land(std::string_view line) {
    ScriptedModel model{"claude-e2e-1"};
    const ScriptedModel::Turn over{Say{"Over.\nChanged: nothing.\nVerified: nothing to "
                                       "run.\nDeferred: nothing.\nNext: nothing."}};
    model.main({{Call{"t0", "bash", R"({"command":"gh pr merge 12 --admin --squash"})"}},
                {Call{"t1", "pr_write", R"({"action":"merge","pr":12})"}},
                over,
                over}); // the watch of the merge wakes it: this gh tells nothing of main's checks
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    LolWorld world{(*provider)->base_url()};
    world.path_first(red_gh(world.home()));
    world.set("LOL_TEST_CLOCK_SPEED=2000");
    const auto ran = world.run(repo->root(), {"-p", std::string(line)});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << model.misses_text());
    CHECK(ran->exit.code == 0);
    Landed out;
    std::ifstream in(world.home() / "gh-calls");
    out.calls.assign(std::istreambuf_iterator<char>(in), {});
    for (const auto& request : (*provider)->requests()) {
        out.told += request.body;
    }
    return out;
}

} // namespace

TEST_CASE("e2e: a PR with a red check is merged neither through the shell nor with pr_write",
          "[e2e]") {
    // Failure first: the shell merged it, and the report said "PRs #12 asked to merge".
    const auto r = land("land PR 12");
    INFO(r.calls);
    CHECK_FALSE(r.calls.contains("pr merge"));
    CHECK(r.told.contains("not run: merge a PR with pr_write"));
    CHECK(r.told.contains("not merged: PR #12 is not green"));
}

TEST_CASE("e2e: the user's own line lets a PR with a red check pass, with pr_write alone",
          "[e2e]") {
    const auto r = land("merge #12 although it is red");
    INFO(r.calls);
    CHECK(r.calls.contains("pr merge 12 --squash --match-head-commit "));
    CHECK_FALSE(r.calls.contains("--admin"));
    CHECK(r.told.contains("PR #12 merged (past: 1 failed: test): merge sha abc"));
}
