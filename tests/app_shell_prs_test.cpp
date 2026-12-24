#include "lol/app/shell_prs.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::test::must;
using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;
using Did = PrAct::Did;
using Rows = std::vector<std::string>;

namespace {

// The call ran from 10:00:00 to 10:01:00 on GitHub's clock.
constexpr ShellPrs::Time kFrom = std::chrono::sys_days{2026y / 12 / 23} + 10h;
constexpr ShellPrs::Time kTo = kFrom + 1min;

std::optional<agent::PrEntry> note(ShellPrs& prs, PrAct act, const std::string& elsewhere = {}) {
    return prs.note(std::move(act), elsewhere, kFrom, kTo);
}

std::string pr(int number,
               std::string_view state,
               std::string_view created,
               std::string_view merged = {},
               std::string_view who = "me") {
    return std::format(
        R"({{"number":{0},"state":"{1}","url":"https://github.com/x/pull/{0}","createdAt":"{2}",)"
        R"("mergedAt":{3},"headRefOid":"abc{0}","author":{{"login":"{4}"}},)"
        R"("mergedBy":{{"login":"{4}"}}}})",
        number,
        state,
        created,
        merged.empty() ? "null" : std::format("\"{}\"", merged),
        who);
}

// What `gh api graphql` prints; `named`: the PRs asked for by number.
std::string answer(std::string_view repo,
                   const std::vector<std::string>& named,
                   const std::vector<std::string>& merged = {},
                   const std::vector<std::string>& opened = {}) {
    const auto joined = [](const std::vector<std::string>& prs) {
        std::string out;
        for (const auto& one : prs) {
            out += (out.empty() ? "" : ",") + one;
        }
        return out;
    };
    std::string fields;
    for (std::size_t i = 0; i < named.size(); ++i) {
        fields += std::format(R"("p{}":{},)", i, named[i]);
    }
    return std::format(R"({{"data":{{"viewer":{{"login":"me"}},"repository":{{)"
                       R"("nameWithOwner":"{}",{}"merged":{{"nodes":[{}]}},)"
                       R"("opened":{{"nodes":[{}]}}}}}}}})",
                       repo,
                       fields,
                       joined(merged),
                       joined(opened));
}

constexpr std::string_view kLongAgo = "2026-01-01T00:00:00Z";
constexpr std::string_view kMeanwhile = "2026-12-23T10:00:30Z";

} // namespace

TEST_CASE("shell prs: what GitHub does not tell either is a row", "[app]") {
    ShellPrs prs;
    prs.begin({}, {"whether #1 was merged: gh pr merge 1 | cat"}); // from before a stop
    CHECK_FALSE(note(prs, {.did = Did::asked, .command = "gh pr merge $PR"}));
    CHECK_FALSE(note(prs, {.did = Did::asked, .sure = false, .command = "gh pr merge $PR; ls"}));
    CHECK_FALSE(note(
        prs, {.did = Did::asked, .number = 7, .sure = false, .command = "gh pr merge 7 | cat"}));
    CHECK_FALSE(note(prs, {.did = Did::opened, .command = "u=$(gh pr create)"}));
    CHECK_FALSE(note(prs, {.did = Did::opened, .sure = false, .command = "u=$(gh pr create); ls"}));
    CHECK_FALSE(note(prs,
                     {.did = Did::asked,
                      .number = 9,
                      .repo = "team/lib",
                      .named = true,
                      .sure = false,
                      .command = "gh pr merge 9 -R team/lib | cat"}));
    const Rows all{"whether #1 was merged: gh pr merge 1 | cat",
                   "which PR was asked to merge: gh pr merge $PR",
                   "whether a PR was merged: gh pr merge $PR; ls",
                   "whether #7 was merged: gh pr merge 7 | cat",
                   "which PR was opened: u=$(gh pr create)",
                   "whether a PR was opened: u=$(gh pr create); ls",
                   "whether team/lib#9 was merged: gh pr merge 9 -R team/lib | cat"};
    CHECK(prs.unknown() == all);
    // No answer, a page instead of one, or one of another shape changes nothing.
    for (const auto* const said : {"", "<html>", "{}", R"({"data":{"repository":null}})"}) {
        CAPTURE(said);
        for (const auto& question : prs.questions({})) {
            CHECK(prs.answered(question, said).empty());
        }
        CHECK(prs.unknown() == all);
    }
    // Nor do PRs that somebody else merged, or at another time.
    for (const auto& question : prs.questions({})) {
        CHECK(prs.answered(question,
                           answer("o/r",
                                  {},
                                  {pr(3, "MERGED", kLongAgo, kLongAgo),
                                   pr(4, "MERGED", kLongAgo, kMeanwhile, "mate")},
                                  {pr(5, "OPEN", kLongAgo), pr(6, "OPEN", kMeanwhile, {}, "mate")}))
                  .empty());
    }
    CHECK(prs.unknown() == all);
}

TEST_CASE("shell prs: a merge by a variable is the one this login merged meanwhile", "[app]") {
    ShellPrs prs;
    CHECK(prs.questions({}).empty()); // nothing is asked for nothing
    CHECK_FALSE(note(prs, {.did = Did::asked, .command = "gh pr merge $PR"}));
    CHECK_FALSE(note(prs, {.did = Did::opened, .command = "u=$(gh pr create)"}));
    const auto questions = prs.questions({});
    REQUIRE(questions.size() == 1);
    CHECK(questions[0].command().contains("gh api graphql"));
    CHECK_FALSE(questions[0].command().contains("GH_REPO"));
    const auto learned = prs.answered(
        questions[0],
        answer("o/r",
               {},
               {pr(8, "MERGED", kLongAgo, kMeanwhile), pr(3, "MERGED", kLongAgo, kLongAgo)},
               {pr(9, "OPEN", kMeanwhile)}));
    REQUIRE(learned.size() == 2);
    CHECK(learned[0].number == 8);
    CHECK(learned[0].state == "merged");
    CHECK(learned[0].merged_at == kMeanwhile);
    CHECK(learned[0].head_sha == "abc8");
    CHECK(learned[1].number == 9);
    CHECK(learned[1].state == "open");
    CHECK(learned[1].url == "https://github.com/x/pull/9");
    CHECK(prs.unknown().empty());
    CHECK(prs.questions({}).empty());
}

TEST_CASE("shell prs: more PRs than lines that may have opened them are nobody's", "[app]") {
    const PrAct opens{.did = Did::opened, .command = "u=$(gh pr create --fill)"};
    const auto ask = [](ShellPrs& prs, const std::vector<std::string>& opened) {
        std::vector<int> out;
        for (const auto& question : prs.questions({})) {
            for (const auto& entry : prs.answered(question, answer("o/r", {}, {}, opened))) {
                out.push_back(entry.number);
            }
        }
        return out;
    };
    const auto p40 = pr(40, "OPEN", kMeanwhile);
    const auto p41 = pr(41, "OPEN", "2026-12-23T10:00:45Z");
    ShellPrs prs;
    CHECK_FALSE(note(prs, opens));
    SECTION("another lol with the same login opened one meanwhile") {
        // Failure first: both went into the ledger, the report and the judge's evidence.
        CHECK(ask(prs, {p41, p40}).empty());
        CHECK(prs.unknown() == Rows{"which PR was opened: u=$(gh pr create --fill)"});
        CHECK(prs.others().empty());
    }
    SECTION("of merges, too") {
        prs.begin();
        CHECK_FALSE(note(prs, {.did = Did::asked, .command = "gh pr merge $PR"}));
        const auto both =
            answer("o/r",
                   {},
                   {pr(8, "MERGED", kLongAgo, kMeanwhile), pr(9, "MERGED", kLongAgo, kMeanwhile)});
        CHECK(prs.answered(prs.questions({}).at(0), both).empty());
        CHECK(prs.unknown() == Rows{"which PR was asked to merge: gh pr merge $PR"});
    }
    SECTION("two lines opened two") {
        CHECK_FALSE(note(prs, opens));
        CHECK(ask(prs, {p41, p40}) == std::vector<int>{41, 40});
        CHECK(prs.unknown().empty());
    }
    SECTION("the other one is of a line that said its number") {
        CHECK(note(prs, {.did = Did::opened, .number = 40, .repo = "o/r"}).has_value());
        CHECK(ask(prs, {p41, p40}) == std::vector<int>{41});
        CHECK(prs.unknown().empty());
    }
    SECTION("the other one can only be of the line before") {
        // It ran from 10:00:50 on, the first one until 10:01:00; GitHub's clock may be 10 s off.
        CHECK_FALSE(prs.note(opens, {}, kFrom + 50s, kTo + 50s));
        const auto p42 = pr(42, "OPEN", "2026-12-23T10:01:40Z");
        CHECK(ask(prs, {p42, p41}) == std::vector<int>{41, 42});
        CHECK(prs.unknown().empty());
    }
}

TEST_CASE("shell prs: a merge that was only asked for is looked up by its number", "[app]") {
    ShellPrs prs;
    const auto asked =
        must(note(prs, {.did = Did::asked, .number = 7, .command = "gh pr merge 7"}));
    CHECK(asked.state == "asked to merge");
    CHECK(prs.unknown().empty()); // it is listed as such
    CHECK_FALSE(note(prs, {.did = Did::asked, .number = 8, .sure = false, .command = "x"}));
    const std::vector<agent::PrEntry> own{asked, {.number = 3, .state = "open"}};
    const auto questions = prs.questions(own);
    REQUIRE(questions.size() == 1);
    CHECK(questions[0].numbers == std::vector<int>{7, 8}); // #3 nobody asked to merge
    CHECK(questions[0].command().contains("p7: pullRequest(number: 7)"));
    const auto learned = prs.answered(
        questions[0],
        answer("o/r", {pr(7, "MERGED", kLongAgo, kMeanwhile, "mate"), pr(8, "OPEN", kLongAgo)}));
    REQUIRE(learned.size() >= 2);
    CHECK(learned[0].state == "merged"); // by a queue, or whoever: it is that one
    CHECK(learned[1].state == "open");   // GitHub refused it
    CHECK(prs.unknown().empty());
}

TEST_CASE("shell prs: another repo's PR is listed with its repo", "[app]") {
    ShellPrs prs;
    CHECK_FALSE(note(prs,
                     {.did = Did::opened,
                      .number = 9,
                      .repo = "team/lib",
                      .named = true,
                      .url = "https://github.com/team/lib/pull/9"}));
    const PrAct merge{.did = Did::asked, .number = 3, .command = "cd ../app && gh pr merge 3"};
    CHECK_FALSE(note(prs, merge, "/work/app"));
    const auto of = [&prs] {
        Rows out;
        for (const auto& other : prs.others()) {
            out.push_back(std::format("{}#{} {}", other.repo, other.number, other.state));
        }
        return out;
    };
    CHECK(of() == Rows{"team/lib#9 open", "/work/app#3 asked to merge"});
    const auto questions = prs.questions({});
    REQUIRE(questions.size() == 1); // the first one's state is known
    CHECK(questions[0].dir == "/work/app");
    CHECK(prs.answered(questions[0], answer("team/app", {pr(3, "MERGED", kLongAgo, kMeanwhile)}))
              .empty());
    CHECK(of() == Rows{"team/lib#9 open", "team/app#3 merged"});
    CHECK(prs.unknown().empty());
    CHECK(prs.others()[1].url == "https://github.com/x/pull/3");

    // A directory or a repo that only the shell knows cannot be asked about.
    prs.begin();
    CHECK_FALSE(note(prs, merge, "$APP"));
    CHECK_FALSE(note(prs, {.did = Did::asked, .named = true, .command = "gh pr merge -R $R $N"}));
    for (const auto& question : prs.questions({})) {
        CHECK(question.dir.empty());
        CHECK(question.repo.empty());
        CHECK(question.numbers.empty()); // the name of this one, at most
    }
    CHECK(of() == Rows{"$APP#3 asked to merge"});
}

TEST_CASE("shell prs: the run's own repo by its name is its own", "[app]") {
    const PrAct by_url{.did = Did::asked,
                       .number = 7,
                       .repo = "O/r", // GitHub's names have no case
                       .named = true,
                       .command = "gh pr merge https://github.com/O/r/pull/7"};
    ShellPrs prs;
    SECTION("known from a PR it opened") {
        CHECK(note(prs, {.did = Did::opened, .number = 7, .repo = "o/r"}).has_value());
        CHECK(must(note(prs, by_url)).state == "asked to merge");
    }
    SECTION("known once GitHub was asked") {
        CHECK_FALSE(note(prs, by_url));
        const auto questions = prs.questions({});
        REQUIRE(questions.size() == 2);
        CHECK(questions[0].repo.empty()); // whose name this checkout has
        CHECK(questions[1].repo == "O/r");
        CHECK(questions[1].command().contains("GH_REPO='O/r' gh api"));
        CHECK(prs.answered(questions[0], answer("o/r", {})).empty());
        const auto learned =
            prs.answered(questions[1], answer("o/r", {pr(7, "MERGED", kLongAgo, kMeanwhile)}));
        REQUIRE(learned.size() == 1);
        CHECK(learned[0].number == 7);
        CHECK(prs.others().empty());
    }
    CHECK(prs.unknown().empty());
}
