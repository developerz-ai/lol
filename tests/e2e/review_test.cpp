// A PR that only a person's review holds: an open lol goes on by itself once somebody reviewed it.
#include "support/repl.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

using namespace lol::e2e;
using namespace std::chrono_literals;
namespace json = boost::json;

namespace {

std::string slurp(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A `gh` of a login that may write, first on lol's PATH: PR #12 is green, and GitHub refuses its
// merge until it is approved. lol looks at it 2000 times as often as in use.
class Forge {
public:
    explicit Forge(Repl& lol) : dir_(lol.world().home() / "forge") {
        std::filesystem::create_directories(dir_);
        is("OPEN", "REVIEW_REQUIRED");
        std::ofstream(dir_ / "gh") << std::format(
            "#!/bin/sh\n"
            "cd '{}'\n"
            "echo \"$*\" >> log\n"
            "case \"$*\" in\n"
            "*viewerPermission*) echo "
            "'{{\"data\":{{\"repository\":{{\"nameWithOwner\":\"acme/widget\","
            "\"defaultBranchRef\":{{\"name\":\"main\"}},\"viewerPermission\":\"WRITE\"}}}}}}' ;;\n"
            "*'object(oid:'*) echo '{{\"data\":{{\"repository\":{{\"ref\":null,\"object\":{{"
            "\"committedDate\":\"2026-12-14T10:05:00Z\",\"checkSuites\":{{\"nodes\":[]}},"
            "\"statusCheckRollup\":null}}}}}}}}' ;;\n"
            "*graphql*) cat status ;;\n"
            "*rules/branches*) echo '[]' ;;\n"
            "*branches/main*) echo '{{\"name\":\"main\"}}' ;;\n"
            "*compare/main...*) echo 0 ;;\n"
            "'pr create '*) echo https://github.com/acme/widget/pull/12 ;;\n"
            "'pr merge '*) grep -q APPROVED status || {{ echo 'GraphQL: Base branch policy "
            "prohibits the merge.' >&2; exit 1; }}; touch merged ;;\n"
            "'pr view '*) [ -e merged ] && s=MERGED || s=OPEN;"
            " echo \"{{\\\"state\\\":\\\"$s\\\",\\\"mergeCommit\\\":{{\\\"oid\\\":\\\"abc\\\"}},"
            "\\\"url\\\":\\\"https://github.com/acme/widget/pull/12\\\"}}\" ;;\n"
            "*) echo 'Logged in to github.com as e2e' ;;\n"
            "esac\n",
            dir_.string());
        std::filesystem::permissions(dir_ / "gh", std::filesystem::perms::owner_all);
        lol.world().path_first(dir_);
        lol.world().set("LOL_TEST_CLOCK_SPEED=2000");
        REQUIRE(lol.repo().git({"remote", "add", "origin", "https://github.com/acme/widget.git"}));
    }

    // The PR as GitHub has it from now on.
    void is(std::string_view state, std::string_view decision) const {
        auto v = json::parse(slurp(LOL_E2E_FIXTURES "/../../fixtures/gh/status_green.json"));
        auto& pr = v.at("data").at("repository").at("pullRequest").as_object();
        pr["state"] = state;
        pr["reviewDecision"] = decision;
        std::ofstream(dir_ / "next") << json::serialize(v);
        std::filesystem::rename(dir_ / "next", dir_ / "status"); // never half of it
    }

    [[nodiscard]] bool merged() const { return std::filesystem::exists(dir_ / "merged"); }

    [[nodiscard]] std::size_t looks() const {
        const auto log = slurp(dir_ / "log");
        std::size_t n = 0;
        for (auto at = log.find("latestReviews"); at != std::string::npos;
             at = log.find("latestReviews", at + 1)) {
            ++n;
        }
        return n;
    }

private:
    std::filesystem::path dir_;
};

const Call kCreate{
    "c", "pr_write", R"({"action":"create","title":"Add it","body":"It is there."})"};

Call merge(const char* id) {
    return {id, "pr_write", R"({"action":"merge","pr":12})"};
}

// main opens the PR, may not merge it, says so, and then does `next`.
ScriptedModel blocked(std::vector<ScriptedModel::Turn> next) {
    ScriptedModel model{"claude-e2e-1"};
    std::vector<ScriptedModel::Turn> turns{
        {kCreate}, {merge("m1")}, {Say{report("WAITS for a review.")}}};
    std::ranges::move(next, std::back_inserter(turns));
    model.main(std::move(turns));
    model.judge({ScriptedModel::met()});
    return model;
}

// Up to the report of the run that the review holds.
void run_until_blocked(Repl& lol) {
    lol.start();
    lol.type("/goal land the change");
    REQUIRE(lol.shows("WAITS for a review."));
    REQUIRE(lol.shows("#12 waits for review"));
    REQUIRE(lol.done());
    CHECK(lol.asked_with("blocked: waits for review") >= 1);
}

} // namespace

TEST_CASE("e2e: lol merges a PR by itself once a person has approved it", "[e2e]") {
    const auto model = blocked({{merge("m2")}, {Say{"LANDED it."}}});
    Repl lol{model};
    const Forge forge{lol};
    run_until_blocked(lol);
    CHECK(lol.since().contains("waiting for a review of #12 (ends when you close lol)"));
    const auto asked = lol.asked().size();
    const auto looks = forge.looks();
    CHECK(lol.stays_quiet(asked)); // it looks, and no model is asked
    CHECK(forge.looks() > looks);

    lol.mark();
    forge.is("OPEN", "APPROVED");
    CHECK(lol.sends("PR #12 waited for a review, and there is news"));
    CHECK(lol.shows("LANDED it."));
    CHECK(lol.shows("1 PR merged"));
    CHECK(forge.merged());
    REQUIRE(lol.done());
    const auto then = lol.asked().size();
    CHECK(then == asked + 2); // one turn: the merge and the word about it
    CHECK(lol.stays_quiet(then));
    CHECK(lol.quit());
}

TEST_CASE("e2e: a PR that somebody else merged is one line, and no model is asked", "[e2e]") {
    const auto model = blocked({});
    Repl lol{model};
    const Forge forge{lol};
    run_until_blocked(lol);
    const auto asked = lol.asked().size();
    lol.mark();
    forge.is("MERGED", "APPROVED");
    CHECK(lol.shows("PR #12 waited for a review and was merged on GitHub"));
    CHECK(lol.stays_quiet(asked));
    CHECK(lol.quit());
}

TEST_CASE("e2e: after an Esc a review wakes nobody, and the next line brings it", "[e2e]") {
    const TempDir dir{"review"};
    const Gate gate{dir.path(), "esc"};
    const auto model = blocked({{Call{"w", "bash", gate.bash()}}, {Say{"HEARD."}}});
    Repl lol{model};
    const Forge forge{lol};
    run_until_blocked(lol);
    lol.type("look at something");
    REQUIRE(lol.reaches(gate));
    lol.esc();
    const auto asked = lol.asked().size();
    forge.is("OPEN", "APPROVED");
    CHECK(lol.stays_quiet(asked));
    lol.type("and now?");
    CHECK(lol.sends("PR #12 waited for a review, and there is news"));
    CHECK(lol.quit());
}

TEST_CASE("e2e: lol -c goes on waiting for a review", "[e2e]") {
    const auto model = blocked({{merge("m2")}, {Say{"LANDED it."}}});
    Repl lol{model};
    const Forge forge{lol};
    run_until_blocked(lol);
    REQUIRE(lol.quit());
    forge.is("OPEN", "APPROVED");
    lol.start({"-c"});
    CHECK(lol.shows("LANDED it."));
    CHECK(forge.merged());
    CHECK(lol.quit());
}
