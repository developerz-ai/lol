#include "lol/agent/history.hpp"
#include "lol/agent/report.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;

constexpr std::string_view kWhole =
    "Search is live.\nChanged: src/api/search.cpp, `docs/search.md`\nVerified: make test → 0\n"
    "PRs: #12 merged\nDeferred: none\nNext: nothing";

std::string joined(std::initializer_list<std::string_view> replies) {
    Report report;
    for (const auto reply : replies) {
        report.add(std::string(reply));
    }
    return report.text();
}

} // namespace

TEST_CASE("report: a reply after it is joined below, never put in its place", "[agent][run]") {
    const auto text = joined({kWhole, "err.txt 09:12, out.txt 09:12"});
    CHECK(text.starts_with(kWhole));
    CHECK(text.ends_with("Since then:\nerr.txt 09:12, out.txt 09:12"));
    CHECK(joined({kWhole, "twice", "twice", " \n"}) == joined({kWhole, "twice"}));
}

TEST_CASE("report: a report about the gap alone does not replace the one about the run",
          "[agent][run]") {
    for (const std::string_view round :
         {"Changed: nothing\nVerified: stat err.txt",
          "The gap is closed.\n\n## Changed\nNone since the last "
          "report.\n## Verified\n`npm test` → 41 passed",
          "**Changed:** No code changed.\n**Verified:** make test"}) {
        CHECK(joined({kWhole, round}) == std::format("{}\n\nSince then:\n{}", kWhole, round));
    }
}

TEST_CASE("report: a later one about a part of the work stands above the whole one",
          "[agent][run]") {
    // What it says is newer, so it comes first; and no later one of its kind parts the two.
    constexpr std::string_view kPart =
        "NaN is refused now.\nChanged: src/api/parse.cpp\nVerified: make test → 0";
    const auto before = std::format("Reported before that:\n{}", kWhole);
    CHECK(joined({kWhole, kPart}) == std::format("{}\n\n{}", kPart, before));
    CHECK(joined({kWhole, kPart, "Pushed."}) ==
          std::format("{}\n\nSince then:\nPushed.\n\n{}", kPart, before));
    // What did not change stays with the report it was said after.
    CHECK(joined({kWhole, "Pushed.", kPart}) ==
          std::format("{}\n\n{}\n\nSince then:\nPushed.", kPart, before));
}

TEST_CASE("report: a later whole one takes the place of all before it", "[agent][run]") {
    // Shorter, and with one file less of three: it is written anew, not copied.
    constexpr std::string_view kAnew =
        "Search is live and refuses NaN.\nChanged: docs/search.md, the API\nVerified: make test → "
        "0\nPRs: #12 merged\nDeferred: none";
    CHECK(joined({kWhole, "Pushed.", kAnew}) == kAnew);
    // A variable that it no longer names may be one the user has to set.
    const auto set = std::format("{}\nSet FEE_MODE first.", kWhole);
    CHECK(joined({set, kAnew}) ==
          std::format("{}\n\nAlso named earlier in the run: FEE_MODE", kAnew));
    // A stub is no report of the run, whatever it names.
    const auto stub = joined({std::format("{}\nAssumed: {}", kWhole, std::string(400, 'a')),
                              "Changed: search.cpp, search.md\nVerified: #12"});
    CHECK(stub.contains("Search is live."));
}

TEST_CASE("report: a later whole report that still names everything takes its place",
          "[agent][run]") {
    constexpr std::string_view kLater =
        "Search is live, with tests.\nChanged: search.cpp, docs/search.md, tests/search_test.cpp\n"
        "Verified: make test → 0 (14 tests)\nPRs: #12, #13 merged";
    CHECK(joined({kWhole, kLater}) == kLater);
}

TEST_CASE("report: one about a part gives way to a newer one about it, the whole one stays",
          "[agent][run]") {
    // Seen: the whole report and its deferral went with the part, and the user read `none`.
    const auto whole = std::format("{}\nDeferred: the migration is not run", kWhole);
    const auto part = [](std::string_view what) {
        return std::format("{} refused now.\nChanged: src/api/parse.cpp\nVerified: make test → 0\n"
                           "Deferred: none",
                           what);
    };
    CHECK(joined({whole, part("NaN is"), part("NaN and Inf are")}) ==
          std::format("{}\n\nReported before that:\n{}", part("NaN and Inf are"), whole));
    // And one of the whole run leaves out the older of its kind, not the part it does not name.
    const std::string anew = "Search is live, and fast.\nChanged: src/api/search.cpp, "
                             "docs/search.md\nVerified: make test → 0\nPRs: #12 merged";
    CHECK(joined({kWhole, part("NaN is"), anew}) ==
          std::format("{}\n\nReported before that:\n{}", anew, part("NaN is")));
}

TEST_CASE("report: one that names no file is replaced only by its own words", "[agent][run]") {
    constexpr std::string_view kFirst =
        "Sign-in needs a token now.\nChanged: the login route, its docs\nVerified: the whole "
        "suite, "
        "green\nDeferred: old sessions are not migrated: everybody has to sign in again";
    constexpr std::string_view kPart =
        "The error for a bad token says what to do now.\nChanged: the wording of one error\n"
        "Verified: the whole suite, green\nDeferred: none";
    CHECK(joined({kFirst, kPart}) == std::format("{}\n\nReported before that:\n{}", kPart, kFirst));
    const std::string again = std::format("{}. The error says so, too.", kFirst);
    CHECK(joined({kFirst, again}) == again);
}

namespace {

constexpr std::string_view kDeferred =
    "\n\nDeferred in an earlier report of this run; lol cannot tell whether it was done since: ";
constexpr std::string_view kWarned =
    "\n\nWarned of in an earlier report of this run; lol cannot tell whether it still holds: ";

// A report of the whole run, as every one below is: only `more` differs.
std::string with(std::string_view more, std::string_view opens = "Search is there.") {
    return std::format(
        "{}\nChanged: search.cpp, search.md\nVerified: #12, make test → 0\n{}", opens, more);
}

// What lol says below `then`, which takes the place of `first`.
std::string left(std::string_view first, std::string_view then) {
    Report report;
    report.add(std::string(first));
    report.add(std::string(then));
    CHECK(report.said() == then); // and that is all the judge reads
    return report.owed();
}

} // namespace

TEST_CASE("report: what was deferred or warned of is never lost", "[agent][run]") {
    const auto none = with("Deferred: none", "Search is live.");
    using Pair = std::pair<std::string_view, std::string>;
    for (const auto& [said, stays] :
         {Pair{"Deferred: old sessions are not migrated; set FEE_MODE first",
               std::format("{}old sessions are not migrated; set FEE_MODE first", kDeferred)},
          Pair{"## Deferred\n\n- the docs\n- macOS has no\n  runner\n\n## Next\nship it",
               std::format("{}the docs; macOS has no runner", kDeferred)},
          Pair{"Deferred: none, but the docs", std::format("{}the docs", kDeferred)},
          Pair{"Deferred: nonexistent keys pass",
               std::format("{}nonexistent keys pass", kDeferred)},
          Pair{"Deferred: none of the keys expire",
               std::format("{}none of the keys expire", kDeferred)},
          Pair{"Deferred:\n- **macOS**: no runner\n- src/**/x: a **slow** one",
               std::format("{}macOS: no runner; src/**/x: a **slow** one", kDeferred)},
          Pair{"Deferred: #13", std::format("{}#13", kDeferred)},
          Pair{"| **Deferred:** | PDF export |\n| **Next:** | nothing |",
               std::format("{}PDF export", kDeferred)},
          Pair{"Deferred: the docs\n**Warning:** restart the workers",
               std::format(
                   "{}the docs{}Warning: restart the workers", kDeferred, kWarned.substr(1))},
          Pair{"Warning:\nrestart the workers\nNext: nothing",
               std::format("{}restart the workers", kWarned)},
          Pair{"Next: you have to restart the workers",
               std::format("{}you have to restart the workers", kWarned)}}) {
        CHECK(left(with(said), none) == stays);
    }
    for (const std::string_view nothing : {"Deferred: none",
                                           "Deferred: Nothing.",
                                           "Deferred: (none)",
                                           "Deferred: -",
                                           "Deferred: —",
                                           "Deferred: n/a",
                                           "Deferred: nothing is left",
                                           "Deferred: none (all of it is in)",
                                           "Deferred: not stated",
                                           "Next: tell the team"}) {
        CAPTURE(nothing);
        CHECK(left(with(nothing), none).empty());
    }
    // It stays however many reports follow, with what was added to an older one, once; until
    // something said since speaks of it, a word about a gap too.
    Report report;
    report.add(with("Deferred: PDF export"));
    report.add("Note: the key is old.");
    report.add(none);
    report.add(with("Deferred: nothing"));
    CHECK(report.owed() ==
          std::format("{}PDF export{}Note: the key is old", kDeferred, kWarned.substr(1)));
    report.add("The export to PDF works now.");
    CHECK(report.owed() == std::format("{}Note: the key is old", kWarned));
}

TEST_CASE("report: what a later one speaks of is not told again as deferred", "[agent][run]") {
    // Seen: finished work told as open for the reason that had stood beside it.
    CHECK(left(with("Deferred: PDF export · it needs a headless browser, and there is none"),
               with("Deferred: none", "Notes can be exported as CSV and PDF."))
              .empty());
    CHECK(left(with("Deferred: the PR is not merged: CI is still running"),
               with("PRs: #14 import · merged\nDeferred: none"))
              .empty());
    const auto first = with("Deferred: the migration of the old sessions is not run");
    CHECK(left(first, with("Deferred: the migration of\n  old sessions has to run")).empty());
    CHECK(left(first, with("Assumed: the migration of old sessions may run now")).empty());
    CHECK(left(with("Deferred: docs"), with("Deferred: docs")).empty());

    // The same words of something else: a line too many claims nothing, one too few is a loss.
    const auto tests = with("Deferred: tests for the login route are not written");
    CHECK(left(tests,
               "It is in.\nChanged: search.cpp, search.md\nVerified: #12, the login route answers "
               "and all old tests pass, those written by hand too\nDeferred: none")
              .ends_with(": tests for the login route are not written"));
    CHECK(left(tests, with("Deferred: none", "The login route answers and old tests pass."))
              .ends_with(": tests for the login route are not written"));
    CHECK(
        left(with("Deferred: docs"), with("Assumed: the docs are in English")).ends_with(": docs"));
    CHECK(left(with("Deferred: Linux, macOS and Windows builds"), with("Assumed: Linux on x64"))
              .ends_with(": Linux, macOS and Windows builds"));
}

TEST_CASE("report: a warning stands until one that says the same, word for word", "[agent][run]") {
    // Seen by a reviewer, twice: other advice of the same words took it away.
    const auto first =
        with("Deferred: none\nWarning: Do not restart workers until the migration finishes");
    for (const std::string_view then :
         {"Deferred: none\nNext: restart workers when the migration finishes",
          "Deferred: none\nWarning: Restart workers if the migration does not finish",
          "Deferred: none\nWarning: Restart workers until the migration finishes, do not wait",
          "Do not restart workers.",
          "Assumed: workers do not restart until the migration finishes"}) {
        CAPTURE(then);
        CHECK(
            left(first, with(then)) ==
            std::format("{}Warning: Do not restart workers until the migration finishes", kWarned));
    }
    for (const std::string_view then :
         {"do not restart workers until the migration finishes.",
          "**Warning:**\nDo not restart `workers`  until the migration finishes!"}) {
        CAPTURE(then);
        CHECK(left(first, with(then)).empty());
    }
    // What stands before a colon is part of it, unless it is only the word for a warning.
    const auto deploy = with("Deferred: none\nDo not deploy: restart workers");
    CHECK(left(deploy, with("Deferred: none\nWarning: restart workers")) ==
          std::format("{}Do not deploy: restart workers", kWarned));
    CHECK(left(deploy, with("Deferred: none\nCaution: do not deploy: restart workers")).empty());
}

TEST_CASE("report: one that goes on with another's text keeps lol's word out of what is said",
          "[agent][run]") {
    Report turn; // a turn has a report of its own, whose text the run goes on with
    turn.add(with("Deferred: PDF export; set FEE_MODE\nWarning: the key is old"));
    turn.add(with("Deferred: none", "Search is live."));
    Report run;
    run.add(turn.text());
    CHECK(run.said() == turn.said());
    CHECK(run.owed() == turn.owed());
    CHECK(run.text() == turn.text());
    run.add(with("Deferred: the PDF export", "Search is live, and fast."));
    CHECK_FALSE(run.owed().contains("PDF export"));
    CHECK(run.owed().contains("set FEE_MODE"));
}

TEST_CASE("report: what the judge sent back stands, whatever its form", "[agent][run]") {
    // As a cheap model wrote it on a real run: no `Changed`, no `Verified`.
    constexpr std::string_view kFree =
        "All endpoints now need a Bearer token; the service stops if NOTES_TOKEN is unset.\n"
        "Changes are on feat/bearer-auth, not committed.";
    const auto after = [&](std::string_view first, std::string_view later) {
        Report report;
        report.add(std::string(first));
        report.stands();
        report.add(std::string(later));
        return report.text();
    };
    constexpr std::string_view kGap =
        "Changed: tests/test_auth.py\nVerified: make test → 0 (7 tests). Every route is covered.";
    CHECK(after(kFree, kGap) == std::format("{}\n\nReported before that:\n{}", kGap, kFree));
    // An answer: a shorter word adds to it, a fuller answer takes its place.
    CHECK(after("The port is 8080.", "Checked: yes.") == "The port is 8080.\n\nSince then:\n"
                                                         "Checked: yes.");
    CHECK(after("The port is 8080.", "The port is 8080, on 127.0.0.1 only.") ==
          "The port is 8080, on 127.0.0.1 only.");
    CHECK(after("I look at src/a.cpp next.", kWhole).starts_with(kWhole));
}

TEST_CASE("report: an answer given again is delivered once", "[agent][run]") {
    // Seen: one two-line answer, printed three times.
    constexpr std::string_view kFirst =
        "The totals are cached in lol.db (table usage_daily), one row a day and model.";
    constexpr std::string_view kAgain =
        "lol.db caches the totals: table usage_daily, one row per day and model, since v1.1.";
    Report report;
    report.add(std::string(kFirst));
    report.stands();
    report.add(std::string(kAgain));
    CHECK(report.text() == kAgain);
    report.add(
        "lol.db caches the totals:  table usage_daily, one row per day and model, since v1.1");
    CHECK(report.text() == kAgain);
    report.add("Rows older than 90 days are pruned.");
    CHECK(report.text() ==
          std::format("{}\n\nSince then:\nRows older than 90 days are pruned.", kAgain));
}

TEST_CASE("report: a correction made of the same words is news, a sentence said again is not",
          "[agent][run]") {
    using Pair = std::pair<std::string_view, std::string_view>;
    for (const auto& [first, then] :
         {Pair{"PR #12 is open. PR #13 is merged.", "PR #12 is merged. PR #13 is open."},
          Pair{"The server allows reads, not writes.", "The server allows writes, not reads."},
          Pair{"Alice can read and Bob cannot.", "Bob can read and Alice cannot."},
          Pair{"Use FEE_MODE.", "Use fee_mode."}}) {
        INFO(then);
        Report answer;
        answer.add(std::string(first));
        answer.stands();
        answer.add(std::string(then));
        CHECK(answer.text() == then);

        Report report;
        report.add(std::format("{}\nChanged: a.cpp\nVerified: make test → 0", first));
        report.add(std::string(then));
        CHECK(report.text().ends_with(std::format("Since then:\n{}", then)));
    }

    Report report;
    report.add("Not all tests pass. CI is red.\nChanged: a.cpp\nVerified: make test → 1");
    const auto before = report.text();
    report.add("CI is red.\nChanged:  a.cpp"); // said, word for word
    CHECK(report.text() == before);
    report.add("All tests pass.");
    CHECK(report.text() == before + "\n\nSince then:\nAll tests pass.");
    report.add("CI is green.");
    report.add("CI is red."); // again: what was said last is what stands
    CHECK(report.text().ends_with("Since then:\nCI is green.\n\nSince then:\nCI is red."));
}

TEST_CASE("report: what a later reply no longer names stays", "[agent][run]") {
    Report report;
    report.add("PR #12 is open.\nChanged: a.cpp\nVerified: make test → 0");
    const auto before = report.text();
    const std::string other =
        "PR #123 is open, on top of it.\nChanged: a.cpp\nVerified: make test → 0, all 40 tests";
    report.add(other);
    CHECK(report.text() == std::format("{}\n\nReported before that:\n{}", other, before));

    Report answer;
    answer.add("The server listens on port 3000, the worker on port 9000.");
    answer.stands();
    answer.add("The server listens on port 3000, as you asked: the worker too.");
    CHECK(answer.text().contains("9000"));
}

TEST_CASE("report: until there is one, the last reply counts, byte for byte", "[agent][run]") {
    CHECK(joined({"I look first.", "The port is 8080.\n"}) == "The port is 8080.\n");
    CHECK(joined({"I look first.", kWhole}) == kWhole);
}

TEST_CASE("report: a run that stopped in the round after its report gets it back", "[agent][run]") {
    Messages stopped{user_message("add search"),
                     calls({call("b1", "bash", {{"command", "make"}})}),
                     say(std::string(kWhole)),
                     user_message("Not done yet. Gaps:\n- x\nContinue.")};
    CHECK(report_before_stop(stopped, "add search").text() == kWhole);
    CHECK_FALSE(report_before_stop(stopped, "another goal").kept());
    auto echoed = stopped; // the judge says it in the goal's words
    echoed.edit(3) = user_message("Not done yet. Gaps:\n- add search to the menu\nContinue.");
    CHECK(report_before_stop(echoed, "add search").text() == kWhole);
    // The report went out with a last call beside it.
    auto beside = stopped;
    beside.edit(2) = calls({call("b2", "bash", {{"command", "git push"}})}, std::string(kWhole));
    Message pushed;
    pushed.role = lol::provider::Role::tool;
    pushed.parts.emplace_back(lol::provider::ToolResult{"b2", "exit=0", false});
    beside.edit(3) = pushed;
    CHECK(report_before_stop(beside, "add search").text() == kWhole);
    beside.edit(2) =
        calls({call("t1", "todo", {{"items", boost::json::array{}}})}, std::string(kWhole));
    CHECK(report_before_stop(beside, "add search").text() == kWhole);
    CHECK_FALSE(report_before_stop({}, "add search").kept());

    auto answered = stopped;
    answered.edit(2) = say("All endpoints need a token now."); // no report by its form, and judged
    CHECK(report_before_stop(answered, "add search").text() == "All endpoints need a token now.");

    auto ended = stopped; // its last turn ended, and nobody could weigh that
    ended.push_back(say("done"));
    CHECK(report_before_stop(ended, "add search").text() ==
          std::format("{}\n\nSince then:\ndone", kWhole));

    // A newer request in the same session, stopped before it reported anything.
    ended.push_back(user_message("add search, but in German"));
    CHECK_FALSE(report_before_stop(ended, "in German").kept());
}

TEST_CASE("report: a run that stopped twice still has what it first reported", "[agent][run]") {
    // Failure first: the turn that goes on in a new lol names the goal, and was taken for its
    // start.
    const auto resumed = [](std::string_view goal) {
        return user_message(std::format(
            "# /goal\nTHE-RULES\n\n{} Check it.\nGoal:\n{}\nThe judge's last gaps:\n- {}\n",
            kResumed,
            goal,
            kNoJudge));
    };
    const Messages twice{user_message("add search"),
                         say(std::string(kWhole)),
                         resumed("add search"),
                         say("All of it is in place, see above.")};
    CHECK(report_before_stop(twice, "add search").text() ==
          std::format("{}\n\nSince then:\nAll of it is in place, see above.", kWhole));

    // A compaction left nothing of what came before that turn.
    CHECK(
        report_before_stop(Messages{resumed("add search"), say(std::string(kWhole))}, "add search")
            .text() == kWhole);

    // An answer is no report by its form, and was delivered all the same, for want of a judge.
    Messages answered{user_message("which port?"), say("The server listens on 8080.")};
    CHECK(report_before_stop(answered, "which port?", true).kept());
    CHECK_FALSE(report_before_stop(answered, "which port?").kept()); // "I wait for the build"
    answered.push_back(resumed("which port?"));
    answered.push_back(say("As I said."));
    CHECK(report_before_stop(answered, "which port?", true).text() ==
          "The server listens on 8080.\n\nSince then:\nAs I said.");
}
