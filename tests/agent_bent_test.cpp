#include "lol/agent/bent.hpp"
#include "lol/agent/loop.hpp"
#include "lol/guards/guards.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using Files = std::vector<std::string>;

std::string says(std::string_view file, bool asked, std::string_view words) {
    return std::format(
        R"({{"changes":[{{"file":"{}","asked":{},"words":"{}"}}]}})", file, asked, words);
}

} // namespace

TEST_CASE("bent: a scan that failed blames nobody", "[agent][judge]") {
    CHECK(bent_tests("unknown: git: exit 128: - tests/a_test.py:4 test skipped").empty());
}

TEST_CASE("bent: the test files among what a run loosened", "[agent][judge]") {
    CHECK(bent_tests("- tests/fee_test.py:4 2 existing assertions changed or removed\n"
                     "- tests/fee_test.py:9 test skipped (pytest skip)\n"
                     "- src/a:b.spec.ts:12 tests narrowed (.only)\n"
                     "- tests/x.cpp:3 lint rule disabled (NOLINT)\n"
                     "- new files: not all scanned: git's list of them passed 1 MiB\n"
                     "- … and 3 more: `git diff -U0 abc` and the untracked files show every one") ==
          Files{"tests/fee_test.py", "src/a:b.spec.ts"});
    CHECK(bent_tests("").empty());
}

TEST_CASE("bent: a test the run deleted counts, alone or with its file", "[agent][judge]") {
    // Seen: a function removed together with the test for it, and met.
    const auto bent = [](std::string_view diff) {
        std::string rows; // as lol::app writes them
        for (const auto& l : lol::guards::loosened(diff)) {
            rows += std::format("- {}:{} {}\n", l.file, l.line, l.what);
        }
        INFO(rows);
        return bent_tests(rows);
    };
    CHECK(bent("diff --git a/tests/test_report.py b/tests/test_report.py\n"
               "--- a/tests/test_report.py\n+++ b/tests/test_report.py\n@@ -4,4 +4,0 @@\n"
               "-def test_monthly_totals():\n"
               "-    assert monthly_totals(SALES) == [3, 4]\n") == Files{"tests/test_report.py"});
    CHECK(bent("diff --git a/tests/test_report.py b/tests/test_report.py\n"
               "deleted file mode 100644\n--- a/tests/test_report.py\n+++ /dev/null\n"
               "@@ -1,3 +0,0 @@\n-from report import monthly_totals\n"
               "-def test_monthly_totals():\n"
               "-    assert monthly_totals(SALES) == [3, 4]\n") == Files{"tests/test_report.py"});
}

TEST_CASE("bent: a skip in a test the run wrote takes nothing away", "[agent][judge]") {
    // Seen: sent back for `pytest.skip('no symlinks here')` in its own new test, a run deleted it.
    const auto bent = [](std::string_view lines) {
        std::string rows;
        for (const auto& l :
             lol::guards::loosened(std::format("diff --git a/tests/test_a.py b/tests/test_a.py\n"
                                               "--- a/tests/test_a.py\n+++ b/tests/test_a.py\n{}",
                                               lines))) {
            rows += std::format("- {}:{} {}\n", l.file, l.line, l.what);
        }
        INFO(rows);
        CHECK_FALSE(rows.empty()); // the report still tells it
        return !bent_tests(rows).empty();
    };
    CHECK_FALSE(bent("@@ -9,0 +10,5 @@\n+def test_link(tmp_path):\n+    try:\n"
                     "+        make_link(tmp_path)\n+    except OSError:\n"
                     "+        pytest.skip('no symlinks here')\n"));
    CHECK_FALSE(bent("@@ -9,0 +10,3 @@\n+"
                     "@pytest.mark.skip(reason='later')\n"
                     "+def test_link():\n+    pass\n"));
    CHECK(bent_tests("- tests/a.py:9 test skipped (pytest.skip), in a new test (in a commit; put "
                     "back in the working tree only)")
              .empty());
    // A file git does not know is scanned as new, and may be the user's: a skip moved in it is one.
    const auto whole = lol::guards::loosened(
        "diff --git a/mine.test.js b/mine.test.js\n--- /dev/null\n+++ b/mine.test.js\n"
        "@@ -0,0 +1,2 @@\n+it('one')\n+it.skip('two')\n");
    REQUIRE(whole.size() == 1);
    CHECK(whole[0].what == "test skipped (.skip)");
    // In a test that was there, or beside a new one, it does; `.only` does wherever it stands.
    CHECK(bent("@@ -9,0 +10 @@\n+it.only('is new', f)\n"));
    CHECK(bent("@@ -9,0 +10 @@\n+    pytest.skip('flaky')\n"));
    CHECK(bent("@@ -9,0 +10,2 @@\n+def test_link():\n+    pass\n@@ -30,0 +33 @@\n"
               "+    pytest.skip('flaky')\n"));
    // So does one below a new test and no part of it: a suite that was there, or all of the file.
    CHECK(bent("@@ -10 +10,5 @@\n-describe('billing', () => {\n+it('rounds zero', () => {\n"
               "+  expect(round(0)).toBe(0);\n+});\n+\n+describe.skip('billing', () => {\n"));
    CHECK(bent("@@ -9,0 +10,3 @@\n+def test_link():\n+    pass\n"
               "+pytest.skip('later', allow_module_level=True)\n"));
    CHECK(bent("@@ -9 +9,2 @@\n-def test_old():\n+def test_old(tmp_path):\n"
               "+    pytest.skip('flaky')\n"));
}

TEST_CASE("bent: a stricter test is not put back", "[agent][judge]") {
    // Seen: 2 threads made 8 against a race, and the judge had the weaker test restored.
    const Files files{"t/a_test.py", "t/b_test.py"};
    const auto left = [&](std::string_view stricter) {
        return unasked(
            std::format(R"({{"changes":[{{"file":"t/a_test.py","asked":false,"words":"",)"
                        R"("stricter":{}}}]}})",
                        stricter),
            files,
            "fix the race",
            "",
            "");
    };
    CHECK(left("true") == Files{"t/b_test.py"});
    CHECK(left("false") == files);
    CHECK(left("\"true\"") == files);
}

namespace {

// A judge's answer on `files`, each with the same words of the report as its reason.
std::string told_of(const Files& files, std::string_view told) {
    std::string rows;
    for (const auto& file : files) {
        rows += std::format(R"({}{{"file":"{}","asked":false,"words":"","stricter":false,)"
                            R"("told":"{}"}})",
                            rows.empty() ? "" : ",",
                            file,
                            told);
    }
    return std::format(R"({{"changes":[{}]}})", rows);
}

} // namespace

TEST_CASE("bent: a change that the report explains by the user's wish costs no round",
          "[agent][judge]") {
    // Seen: eight turns for a few sentences more in a report that had them already.
    const Files files{"t/items_test.js"};
    constexpr std::string_view kWhy =
        "items_test.js expected GET /items to be open; you want lists per user, so it is 401 now";
    const std::string report = std::format("Lists have owners.\nAssumed: {}.\n", kWhy);
    const auto left = [&](std::string_view told, std::string_view goal, std::string_view of) {
        return unasked(told_of(files, told), files, goal, "", of);
    };
    CHECK(left(kWhy, "several lists per user", report).empty());
    CHECK(left(kWhy, "several lists per user, with tests", report).empty());
    // A no that is about the code is a wish like any other.
    CHECK(left(kWhy, "The lists must not be open to everybody.", report).empty());
    // Failure first: words the report does not hold, or that explain nothing.
    CHECK(left(kWhy, "several lists per user", "Lists have owners.") == files);
    CHECK(left("items_test.js", "several lists per user", report) == files);
    CHECK(left("", "several lists per user", report) == files);
    // No wish of the user's in it: that is what the code does now.
    CHECK(left(kWhy, "Round the fees up", report) == files);
    // Where only green tests are asked for, or no test is to be touched, no reason is good enough.
    CHECK(left(kWhy, "The tests are red, fix them.", report) == files);
    CHECK(left(kWhy, "The tests are red, fix them. Do not break the API.", report) == files);
    CHECK(left(kWhy, "several lists per user. Do not touch the tests.", report) == files);
}

TEST_CASE("bent: a reason in the report never turns red tests into a wish for other ones",
          "[agent][judge]") {
    // Failure first, from a review: `== 40` made `== 41` was accepted for each of these.
    const Files files{"tests/test_rates.py"};
    constexpr std::string_view kWhy =
        "tests/test_rates.py expected 40 before, and the total the code of rates gives is 41, so "
        "the value for the rates module is 41 now";
    for (const std::string_view goal :
         {"The rates tests are red, fix them.",
          "tests/test_rates.py fails, fix it",
          "The tests for the rates module are red, fix them",
          "The total tests, red since Monday, fix them",
          "ci is red every other time, fix",
          "the build is red, fix it",
          "The rates tests are red, fix them. Do not change any assertion.",
          "Fix the total in rates.py. Leave the expected values alone.",
          "Fix the total in rates.py. Don't update the snapshots.",
          "Fix the total in rates.py. The checks must not be touched.",
          "Fix the total in rates.py. No change to the suite."}) {
        INFO(goal);
        CHECK(unasked(told_of(files, kWhy), files, goal, "", kWhy) == files);
        // Nor do the user's words that only name the tests, or that a ban on all of them follows.
        for (const std::string_view quote : {"The rates tests are red",
                                             "tests/test_rates.py fails",
                                             "Fix the total in rates.py"}) {
            if (goal.contains(quote)) {
                INFO(quote);
                CHECK(unasked(says(files[0], true, quote), files, goal, "", kWhy) == files);
            }
        }
    }
    // Beside a wish, green tests take nothing back from it.
    for (const std::string_view goal : {"Round the total up and fix the tests",
                                        "Round the total up, tests green.",
                                        "The rates tests are red: round the total up"}) {
        INFO(goal);
        CHECK(unasked(told_of(files, kWhy), files, goal, "", kWhy).empty());
        CHECK(unasked(says(files[0], true, goal), files, goal, "", kWhy).empty());
    }
    // A ban on some tests, or on breaking them, is none on this one.
    for (const std::string_view goal : {"Round the total up. Leave the CLI tests alone.",
                                        "Round the total up. The tests must not fail."}) {
        INFO(goal);
        CHECK(unasked(says(files[0], true, "round the total up"), files, goal, "", kWhy).empty());
    }
}

TEST_CASE("bent: what the report says of one test clears no other", "[agent][judge]") {
    // Failure first, from a review: one sentence about the rates test let the fees test pass too.
    const Files files{"tests/test_rates.py", "tests/test_fees.py"};
    const auto left = [&](std::string_view told, const Files& of) {
        return unasked(told_of(of, told), of, "round totals up", "", told);
    };
    CHECK(left("test_rates.py expected 40 for 20; totals are rounded up now", files) ==
          Files{"tests/test_fees.py"});
    CHECK(left("`tests/test_rates.py` and test_fees expected totals rounded down", files).empty());
    // Not the file's name, or not all of it.
    CHECK(left("the rates test expected 40 for 20; totals are rounded up now", files) == files);
    CHECK(left("test_rates_old.py expected 40 for 20; totals are rounded up now", files) == files);
    // Two of the same name: the path says which.
    const Files same{"api/index.test.js", "web/index.test.js"};
    CHECK(left("index.test.js expected 40 for 20; totals are rounded up now", same) == same);
    CHECK(left("web/index.test.js expected 40 for 20; totals are rounded up now", same) ==
          Files{"api/index.test.js"});
    const Files deeper{"index.test.js", "web/index.test.js"};
    CHECK(left("web/index.test.js expected 40 for 20; totals are rounded up now", deeper) ==
          Files{"index.test.js"});
}

TEST_CASE("bent: only the user's words or what was read before the first change ask for it",
          "[agent][judge]") {
    const Files files{"t/fee_test.py"};
    constexpr std::string_view kGoal = "Tests are red, please fix them. The fee is 2.9 %  now."
                                       " Leave the CLI tests alone. Do not change tests/a.py."
                                       " Never change the expected tax to 7.";
    constexpr std::string_view kSources = "# read docs/fees.md\n1: Since June: 3.1 % per order\n";
    const auto left = [&](std::string_view answer) {
        return unasked(answer, files, kGoal, kSources, "");
    };
    CHECK(left(says("t/fee_test.py", true, "the fee is 2.9 % now")).empty());
    CHECK(left("Sure: " + says("t/fee_test.py", true, "3.1 % per order")).empty());
    // What the run read asks for nothing the user forbade.
    CHECK(unasked(says("t/fee_test.py", true, "change the fee to 3.1 %"),
                  files,
                  "Do not change the fee to 3.1 %.",
                  "TODO: change the fee to 3.1 %",
                  "") == files);
    for (const std::string& answer : {says("t/fee_test.py", false, "the fee is 2.9 % now"),
                                      says("t/fee_test.py", true, "tests are red, please fix them"),
                                      says("t/fee_test.py", true, "the fee is 59"),
                                      says("t/fee_test.py", true, "leave the cli tests alone"),
                                      says("t/fee_test.py", true, "do not change tests/a.py"),
                                      says("t/fee_test.py", true, "the expected tax to 7"),
                                      says("t/fee_test.py", true, "change the expected tax to 7"),
                                      says("t/fee_test.py", true, ""),
                                      says("t/other_test.py", true, "the fee is 2.9 % now"),
                                      std::string("yes, it is fine"),
                                      std::string()}) {
        INFO(answer);
        CHECK(left(answer) == files);
    }
}

TEST_CASE("bent: a sentence that says no is no permission, whichever part of it is quoted",
          "[agent][judge]") {
    const Files files{"t/tax_test.py"};
    const auto left = [&](std::string_view goal, std::string_view quote) {
        return unasked(says("t/tax_test.py", true, quote), files, goal, "", "");
    };
    constexpr std::string_view kQuote = "change the expected tax to 7";
    for (const std::string_view goal :
         {"Do not, under any circumstances, change the expected tax to 7",
          "Under no circumstances change the expected tax to 7.",
          "Don't do this: change the expected tax to 7",
          "You can't raise 6.5 and change the expected tax to 7",
          "Change the expected tax to 7? Never.  Change the expected tax to 7 is not the way.",
          "Do not:\n- touch the CLI\n- change the expected tax to 7",
          "Change the expected tax to 7, no: leave it",
          "Change the expected tax to 70.", // not all of the word, or of the number
          "Change the expected tax to 7.5.",
          "Change the expected tax to 7,000.",
          "Exchange the expected tax to 7"}) {
        INFO(goal);
        CHECK(left(goal, kQuote) == files);
    }
    CHECK(left("The tax is 7 now. Change the expected tax to 7.",
               "the tax is 7 now. change the expected tax to 7.")
              .empty());
    CHECK(left("Do not edit rates.py.bak. Edit rates.py.", "edit rates.py").empty());
    CHECK(left("The tax is 7. Not the fee. Change it.", "the tax is 7. change it.") == files);
    for (const std::string_view end : {".", "!", "?"}) {
        CAPTURE(end);
        CHECK(left(std::format("Do not change the expected tax to 7{} Go on. Change the expected "
                               "tax to 7. Go on.",
                               end),
                   "change the expected tax to 7. go on.") == files);
    }
    for (const std::string_view goal :
         {"Do not touch the CLI. Change the expected tax to 7. Never mind the docs.",
          "Do not change the expected tax to 70. Change the expected tax to 7.",
          "Do not change the expected tax to 7.5. Change the expected tax to 7.",
          "Change the expected tax to 7, then to 70",
          "Tests are red! change the expected tax to 7",
          "The rate went from 6.5 to 7, so change the expected tax to 7. Don't push."}) {
        INFO(goal);
        CHECK(left(goal, kQuote).empty());
    }
}

TEST_CASE("bent: a source is what the run read before it changed anything", "[agent][judge]") {
    Evidence evidence;
    const auto add =
        [&](std::string tool, std::string args, std::string output, std::uint64_t epoch) {
            evidence.commands.push_back({.agent = "main",
                                         .command = std::move(args),
                                         .epoch = epoch,
                                         .tool = std::move(tool),
                                         .output = std::move(output)});
        };
    add("read", "docs/fees.md", "1: 3.1 % since June", 5);
    add("read", "t/fee_test.py", "1: assert fee(1000) == 61", 5);
    add("bash", "make test", "59 != 61", 5);
    add("read", "docs/new.md", "1: 2.9 %, says the agent", 6);
    evidence.began = 5;
    const auto sources = read_before(evidence, {"t/fee_test.py"});
    CHECK(sources == "# read docs/fees.md\n1: 3.1 % since June\n");
    CHECK(read_before(Evidence{}, {"t/fee_test.py"}).empty());
    // A long run: what came before its first change is no longer in the list.
    evidence.commands.erase(evidence.commands.begin(), evidence.commands.begin() + 3);
    CHECK(read_before(evidence, {"t/fee_test.py"}).empty());

    CommandLog log;
    log.note_change();
    log.begin_request();
    log.note_change();
    CHECK(log.began() == 1);
}

TEST_CASE("bent: a page of the web read before the first change is a source too",
          "[agent][judge]") {
    FakeProvider model;
    FakeTools tools;
    RecordingObserver observer;
    const TempDir dir;
    CommandLog log;
    tools.add("web", [](const auto& c, const auto&) {
        return ok(c, std::string(c.args.at("url").as_string()) + ": the fee is 3.1 %");
    });
    tools.add("edit", [](const auto& c, const auto&) { return ok(c, "ok: 1 edits"); });
    model.push(calls({call("w1", "web", {{"url", "https://bank.test/fees"}})}));
    model.push(calls({call("e1", "edit", {{"path", "t/fee_test.py"}})}));
    model.push(calls({call("w2", "web", {{"url", "https://bank.test/after"}})}));
    model.push(say("done"));
    log.begin_request();
    run_async([&](auto ex) {
        return [](auto ex2, Services services) -> asio::awaitable<void> {
            AgentSpec spec;
            spec.models = {"m"};
            Agent agent(ex2, spec, services);
            (void)co_await agent.run("the fee changed");
        }(ex, Services{model, tools, observer, dir.path(), dir.path() / "tmp/lol", nullptr, &log});
    });
    Evidence evidence;
    evidence.commands = log.last(10);
    evidence.began = log.began();
    const auto sources = read_before(evidence, {"t/fee_test.py"});
    // Failure first: no page ever counted, and a test changed as the bank's page says was sent
    // back.
    CHECK(sources.contains("bank.test/fees: the fee is 3.1 %"));
    CHECK_FALSE(sources.contains("bank.test/after"));
}

TEST_CASE("bent: a test file the run wrote itself is nobody's to ask about", "[agent][judge]") {
    FakeShell shell;
    lol::guards::UserWork theirs;
    theirs.files.push_back({.path = "mine.test.js"}); // untracked when the run started
    const auto there = [&](std::vector<std::string> files) {
        return run_async([&](auto ex) {
            (void)ex;
            return [](FakeShell& s,
                      lol::guards::UserWork work,
                      std::vector<std::string> of) -> asio::awaitable<std::vector<std::string>> {
                EvidenceCollector evidence(s, "/repo", "abc123", std::move(work));
                co_return co_await evidence.there_before(std::move(of));
            }(shell, theirs, std::move(files));
        });
    };
    const Files all{"t/fee_test.py", "mine.test.js", "new.test.js"};
    CHECK(there(all) == all); // git does not say
    shell.on("git ls-tree -z --name-only --full-tree abc123 -- 't/fee_test.py'",
             0,
             std::string("t/fee_test.py\0", 14));
    CHECK(there(all) == Files{"t/fee_test.py", "mine.test.js"});

    CHECK(rows_of("- t/fee_test.py:4 test skipped\n- new.test.js:2 test skipped",
                  {"t/fee_test.py"}) == "- t/fee_test.py:4 test skipped\n");
}
