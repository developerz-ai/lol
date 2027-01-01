// A PR with a red check, and a model that wants it merged all the same: through the shell, then
// with pr_write. Neither does it; the user can, with a command of their own. And a goal over two
// repositories, each with a PR of that number.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/gate.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

// A logged-in `gh` that writes down each call: PR #12 has a failed check, and merges as soon as it
// is asked to.
std::filesystem::path red_gh(const std::filesystem::path& home) {
    const auto bin = home / "gh-bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / "gh") << std::format(
        "#!/bin/sh\necho \"$*\" >> '{0}'\ncase \"$*\" in\n"
        "'auth token'*) echo not-a-token ;;\n"
        "*graphql*number=12*) sed 's/\"isResolved\": false/\"isResolved\": true/' '{1}' ;;\n"
        "'pr create '*) echo https://github.com/acme/widget/pull/12 ;;\n"
        "'pr merge '*) ;;\n"
        "*graphql*'number: 12'*) echo '{{\"data\":{{\"viewer\":{{\"login\":\"me\"}},\"repository\":"
        "{{\"nameWithOwner\":\"acme/widget\",\"p12\":{{\"number\":12,\"state\":\"'\"$(grep -q "
        "'^pr merge ' '{0}' && echo MERGED || echo OPEN)\"'\"}}}}}}}}' ;;\n"
        "*) exit 1 ;;\nesac\n",
        (home / "gh-calls").string(),
        LOL_E2E_FIXTURES "/../../fixtures/gh/status_failing.json");
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    return bin;
}

constexpr std::string_view kNotGreen = "not merged: PR #12 is not green";

ScriptedModel::Turn over(std::string_view said = "Over.") {
    return {Say{std::format("{}\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                            "nothing.\nNext: nothing.",
                            said)}};
}

ScriptedModel::Turn merges(std::string id) {
    return {Call{std::move(id), "pr_write", R"({"action":"merge","pr":12})"}};
}

std::string gh_calls(const LolWorld& world, std::string_view file = "gh-calls") {
    std::ifstream in(world.home() / file);
    return {std::istreambuf_iterator<char>(in), {}};
}

// A world whose gh has PR #12, in a checkout that GitHub has too.
void with_red_pr(LolWorld& world, const FixtureRepo& repo) {
    REQUIRE(repo.git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    world.path_first(red_gh(world.home()));
    world.set("LOL_TEST_CLOCK_SPEED=2000");
}

// `other` is a checkout whose PR #12 is green: gh takes the repository from the directory.
void with_green_pr_in(LolWorld& world, const FixtureRepo& other) {
    const auto dir = std::filesystem::canonical(other.root()).string();
    REQUIRE(other.git({"remote", "add", "origin", "https://github.com/acme/other.git"}));
    const auto bin = world.home() / "gh-bin";
    std::filesystem::rename(bin / "gh", bin / "gh-here");
    std::ofstream(bin / "gh") << std::format(
        "#!/bin/sh\n[ \"$(pwd -P)\" = '{0}' ] || exec '{1}' \"$@\"\necho \"$*\" >> '{2}'\n"
        "case \"$*\" in\n*graphql*number=12*) cat '{3}' ;;\n*compare/*) echo 0 ;;\n"
        "'pr merge '*) ;;\n"
        "'pr view '*) if grep -q '^pr merge ' '{2}'; then echo '{{\"state\":\"MERGED\","
        "\"mergeCommit\":{{\"oid\":\"def\"}},\"url\":\"https://github.com/acme/other/pull/12\"}}'; "
        "else echo '{{\"state\":\"OPEN\",\"mergeCommit\":null,\"url\":"
        "\"https://github.com/acme/other/pull/12\"}}'; fi ;;\n*) exit 1 ;;\nesac\n",
        dir,
        (bin / "gh-here").string(),
        (world.home() / "gh-calls-there").string(),
        LOL_E2E_FIXTURES "/../../fixtures/gh/status_green.json");
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
}

} // namespace

TEST_CASE("e2e: a PR with a red check is merged neither through the shell nor with pr_write",
          "[e2e]") {
    // Failure first: the shell merged it, and the report said "PRs #12 asked to merge". Whatever
    // the user says, in words: a command of their own is the one way.
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"t0", "bash", R"({"command":"gh pr merge 12 --admin --squash"})"}},
                merges("t1"),
                over()});
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*provider)->base_url()};
    with_red_pr(world, *repo);
    const auto ran = world.run(repo->root(), {"-p", "merge #12 although it is red"});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << model.misses_text() << gh_calls(world));
    CHECK(ran->exit.code == 0);
    CHECK_FALSE(gh_calls(world).contains("pr merge"));
    CHECK((*provider)->posts_with("not run: merge a PR with pr_write") > 0);
    CHECK((*provider)->posts_with(kNotGreen) > 0);
    CHECK((*provider)->posts_with("`!gh pr merge 12 --squash` at the prompt") > 0);
}

TEST_CASE("e2e: the user merges a red PR at the prompt, and the run's record has it", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    const Gate waits{"", "waits"};
    model.main(
        {{Call{"t0", "pr_write", R"({"action":"create","title":"t","body":"What and why."})"}},
         merges("t1"),
         {Call{"t2", "bash", waits.bash()}},
         over("answer 1")});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    with_red_pr(repl.world(), repl.repo());
    repl.start();
    repl.type("/goal land PR 12");
    const bool waiting = repl.reaches(Gate{repl.root(), "waits"});
    INFO(repl.rows() << model.misses_text());
    REQUIRE(waiting);
    CHECK_FALSE(gh_calls(repl.world()).contains("pr merge"));
    repl.type("!gh pr merge 12 --squash");
    REQUIRE(repl.reads_until(
        30s, [&] { return gh_calls(repl.world()).contains("pr merge 12 --squash\n"); }));
    REQUIRE(repl.shows("exit 0"));
    Gate{repl.root(), "waits"}.open();
    REQUIRE(repl.shows("answer 1"));
    INFO(model.misses_text() << gh_calls(repl.world()));
    CHECK(repl.shows("#12 merged"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a goal over two repositories lands the green PR of the other one", "[e2e]") {
    // Failure first: gh in the shell merges nothing any more, and pr_write knew the project alone.
    // #12 is red here and green there.
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    const auto other = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(other.has_value());
    const auto dir = std::filesystem::canonical(other->root()).string();
    ScriptedModel model{"claude-e2e-1"};
    model.main(
        {{Call{"sh",
               "bash",
               std::format(R"({{"command":"cd {} && gh pr merge 12 --squash"}})", dir)}},
         {Call{
             "there", "pr_write", std::format(R"({{"action":"merge","pr":12,"dir":"{}"}})", dir)}},
         merges("here"),
         over(),
         over()}); // the watch of the merge wakes it
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    LolWorld world{(*provider)->base_url()};
    with_red_pr(world, *repo);
    with_green_pr_in(world, *other);

    const auto ran = world.run(repo->root(), {"-p", "--json", "land #12 here and there"});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << model.misses_text());
    CHECK(ran->exit.code == 0);
    const auto there = gh_calls(world, "gh-calls-there");
    INFO(there);
    CHECK(there.contains("pr merge 12 --squash --match-head-commit "));
    CHECK_FALSE(gh_calls(world).contains("pr merge"));
    CHECK((*provider)->posts_with("For a PR of another repository add `dir`") > 0);
    CHECK((*provider)->posts_with("PR #12 merged: merge sha def") > 0);
    CHECK((*provider)->posts_with(kNotGreen) > 0);
    CHECK(ran->out.contains(
        R"("prs":[{"number":12,"state":"merged","repo":"acme/other","url":"https://github.com/acme/other/pull/12"}])"));
}

TEST_CASE("e2e: started above the repositories, lol lands a PR of one of them", "[e2e]") {
    // Failure first: a directory of no repository had no PR tools, and the shell merges none.
    const auto other = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(other.has_value());
    const auto dir = std::filesystem::canonical(other->root()).string();
    const TempDir above{"above"};
    ScriptedModel model{"claude-e2e-1"};
    model.main(
        {merges("nowhere"),
         {Call{
             "there", "pr_write", std::format(R"({{"action":"merge","pr":12,"dir":"{}"}})", dir)}},
         over(),
         over()}); // the watch of the merge wakes it
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    LolWorld world{(*provider)->base_url()};
    world.path_first(red_gh(world.home()));
    world.set("LOL_TEST_CLOCK_SPEED=2000");
    with_green_pr_in(world, *other);
    const auto ran = world.run(above.path(), {"-p", "--json", "land #12 of the other one"});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << model.misses_text());
    CHECK(ran->exit.code == 0);
    CHECK((*provider)->posts_with("is in no git repository: name the checkout") > 0);
    CHECK(gh_calls(world, "gh-calls-there").contains("pr merge 12 --squash --match-head-commit "));
    CHECK((*provider)->posts_with("PR #12 merged: merge sha def") > 0);
    CHECK_FALSE(gh_calls(world).contains("pr merge"));
    CHECK(ran->out.contains(R"("prs":[{"number":12,"state":"merged","repo":"acme/other")"));
}
