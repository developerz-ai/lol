#include "lol/agent/evidence.hpp"
#include "lol/agent/verdict.hpp"
#include "lol/tools/web/look.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What the judge says, read; and that it holds a run to the user's words.
namespace {

using namespace lol::agent;

// A judge's answer to a run, as lol takes it.
Verdict held(std::string_view goal,
             const std::vector<std::string>& items,
             boost::json::array said, // of the items
             const std::vector<std::string>& gaps,
             const Evidence& evidence = {}) {
    const boost::json::object reply{{"items", std::move(said)},
                                    {"gaps", boost::json::value_from(gaps)},
                                    {"verdict", "not_met"}};
    auto verdict = parse_verdict(boost::json::serialize(reply));
    REQUIRE(verdict);
    return without_wishes(std::move(*verdict), goal, items, evidence);
}

boost::json::object item(int n, std::string_view asked, int call) {
    return {{"item", n}, {"asked", asked}, {"call", call}};
}

Evidence known(bool no_browser, std::vector<std::string> sent_back = {}, std::string data = {}) {
    Evidence out;
    out.no_browser = no_browser;
    out.sent_back = std::move(sent_back);
    out.data = std::move(data);
    return out;
}

} // namespace

TEST_CASE("verdict: garbage, missing verdict, bad JSON are errors", "[agent][judge]") {
    CHECK_FALSE(parse_verdict("I think it is done."));
    CHECK_FALSE(parse_verdict("{\"gaps\": []}"));
    CHECK_FALSE(parse_verdict("{\"verdict\": \"maybe\"}"));
    CHECK_FALSE(parse_verdict("{\"verdict\": \"met\""));
}

TEST_CASE("verdict: a comma behind the last item is read past, a broken one says what is wrong",
          "[agent][judge]") {
    // Failure first: five times the same question, five times the same comma, and a finished run
    // ended without a verdict.
    const auto v = parse_verdict("{\"verdict\": \"not_met\", \"gaps\": [\"a\", \"b\",],}");
    REQUIRE(v);
    CHECK(v->gaps == std::vector<std::string>{"a", "b"});

    const auto said = [](std::string_view text) {
        const auto broken = parse_verdict(text);
        REQUIRE_FALSE(broken);
        return broken.error();
    };
    CHECK(
        said("Checked {config}: {\"verdict\": \"met\" \"gaps\": []}").ends_with("`\"gaps\": []}`"));
    CHECK(said("{\"verdict\": \"met\", \"gaps\": [").contains("it is not closed"));
    CHECK(said("looks good to me").starts_with("no JSON object"));
    CHECK(said("{\"verdict\": \"maybe\"}").contains("has no \"verdict\""));
}

TEST_CASE("verdict: only a goal that is not met can wait", "[agent][judge]") {
    CHECK(parse_verdict(R"({"verdict":"not_met","gaps":["x"],"wait":true})")->wait == true);
    CHECK(parse_verdict(R"({"verdict":"not_met","gaps":["x"],"wait":false})")->wait == false);
    CHECK(parse_verdict(R"({"verdict":"met","gaps":[],"wait":true})")->wait == false);
    // The judge did not say.
    CHECK(parse_verdict(R"({"verdict":"not_met","gaps":["x"]})")->wait == std::nullopt);
    CHECK(parse_verdict(R"({"verdict":"not_met","gaps":["x"],"wait":"yes"})")->wait ==
          std::nullopt);
}

TEST_CASE("verdict: fenced JSON, gaps, progress default", "[agent][judge]") {
    auto v = parse_verdict("```json\n{\"verdict\": \"not_met\", \"gaps\": [\"run the tests\", "
                           "\"\"], \"progress\": false}\n```");
    REQUIRE(v);
    CHECK_FALSE(v->met);
    CHECK(v->gaps == std::vector<std::string>{"run the tests"});
    CHECK_FALSE(v->progress);
    auto bare = parse_verdict("{\"verdict\": \"not_met\"}");
    REQUIRE(bare);
    CHECK(bare->progress);
    CHECK(bare->gaps.size() == 1); // a not_met with no gap still tells the agent what to do
}

TEST_CASE("verdict: met or not is read however it is spelled", "[agent][judge]") {
    // Asked again, the same model spells it the same way: five tries, and a finished run deferred.
    for (const auto* no : {"not met", "NOT_MET", "Not-Met", "unmet"}) {
        const auto v = parse_verdict(std::format(R"({{"verdict": "{}", "gaps": ["x"]}})", no));
        REQUIRE(v);
        CHECK_FALSE(v->met);
    }
    CHECK(parse_verdict(R"({"verdict": "Met"})").value_or(Verdict{}).met);
    CHECK_FALSE(parse_verdict(R"({"verdict": "partially met"})"));
}

TEST_CASE("verdict: braces in the prose around it do not hide the verdict", "[agent][judge]") {
    auto v = parse_verdict("Checked {config} and {\"x\": 1}: {\"verdict\": \"met\", \"gaps\": []}");
    REQUIRE(v);
    CHECK(v->met);
    CHECK_FALSE(parse_verdict("Checked {config}: {\"x\": 1}"));
}

TEST_CASE("verdict: an object nested in other JSON is never the verdict", "[agent][judge]") {
    CHECK_FALSE(parse_verdict("{\"example\": {\"verdict\": \"met\"}}"));
    auto v = parse_verdict("{\"note\": 1} then {\"verdict\": \"not_met\", \"gaps\": [\"x\"]}");
    REQUIRE(v);
    CHECK_FALSE(v->met);
}

TEST_CASE("verdict: an array is no verdict, an unclosed one is read past", "[agent][judge]") {
    CHECK_FALSE(parse_verdict("[{\"verdict\": \"met\"}]"));
    // No value, so the scan goes on behind its bracket, as it does after `Checked {config}`.
    CHECK(parse_verdict("[{\"verdict\": \"met\"}").value_or(Verdict{}).met);
}

TEST_CASE("verdict: proofs name items by number or text, bad ones are skipped", "[agent][judge]") {
    const auto v = parse_verdict(R"({"verdict": "met", "proved": [{"item": 2, "call": 7},
        {"item": "tests pass", "call": 3}, {"item": 1}, {"item": 0, "call": 4}, {"call": 9},
        "x"]})");
    REQUIRE(v);
    REQUIRE(v->proved.size() == 2);
    CHECK(v->proved[0] == Verdict::Proof{.item = 2, .call = 7});
    CHECK(v->proved[1] == Verdict::Proof{.text = "tests pass", .call = 3});
}

TEST_CASE("verdict: the last verdict object wins; met beside not_met is not_met",
          "[agent][judge]") {
    auto drafted = parse_verdict(
        "Draft: {\"verdict\": \"met\"}\nOn second look:\n{\"verdict\": \"not_met\", \"gaps\": "
        "[\"no test ran\"]}");
    REQUIRE(drafted);
    CHECK_FALSE(drafted->met);
    CHECK(drafted->gaps == std::vector<std::string>{"no test ran"});
    // A doubt anywhere stands: not_met beside a later met is not_met.
    auto doubted = parse_verdict("{\"verdict\": \"not_met\", \"gaps\": [\"x\"]}\nNow it "
                                 "ran:\n{\"verdict\": \"met\"}");
    REQUIRE(doubted);
    CHECK_FALSE(doubted->met);
    CHECK(doubted->gaps == std::vector<std::string>{"x"});
    auto revised = parse_verdict("{\"verdict\": \"not_met\", \"gaps\": [\"a\"]}\n"
                                 "{\"verdict\": \"not_met\", \"gaps\": [\"b\"]}");
    REQUIRE(revised);
    CHECK(revised->gaps == std::vector<std::string>{"b"});
}

TEST_CASE("verdict: what the judge says of each item is its proof, or that nobody asked for it",
          "[agent][judge]") {
    const auto v = parse_verdict(R"({"verdict": "not_met", "gaps": ["x"], "items": [
        {"item": 1, "asked": "a dashboard", "call": 7}, {"item": 2, "asked": "", "call": 0},
        {"item": 3, "asked": null}, {"item": 4, "call": 9}, {"item": 0, "asked": ""}, "y"]})");
    REQUIRE(v);
    REQUIRE(v->proved.size() == 2);
    CHECK(v->proved[0] == Verdict::Proof{.item = 1, .call = 7});
    CHECK(v->proved[1] == Verdict::Proof{.item = 4, .call = 9});
    CHECK(v->wishes == std::vector<std::size_t>{2, 3}); // silent about item 4: no wish
    CHECK(v->unproved.empty());
}

TEST_CASE("verdict: a run is not sent back for a wish of the agent's own", "[agent][judge]") {
    const std::vector<std::string> items{
        "the page shows the totals", "It opens on a phone", "the totals add up"};
    const std::string_view goal = "a page with the totals";
    const auto left = [&](std::vector<std::string> gaps, std::vector<std::size_t> wishes) {
        return without_wishes(
            Verdict{.gaps = std::move(gaps), .wishes = std::move(wishes)}, goal, items, {});
    };
    const auto done = left({"item 2: bind to the network", "\"it opens on a phone\": try it"}, {2});
    CHECK(done.met);
    CHECK(done.gaps.empty());

    const auto owed =
        left({"Item 2: bind to it", "item 1: show them", "\"totals\": sum them"}, {2, 3});
    CHECK_FALSE(owed.met);
    CHECK(owed.gaps == std::vector<std::string>{"item 1: show them", "\"totals\": sum them"});

    // The user's words count, whatever the judge says of an item that has them too.
    CHECK_FALSE(left({"\"with the totals\": show them"}, {1, 2, 3}).met);
    CHECK_FALSE(left({"item 2: bind to it"}, {}).met);
    CHECK_FALSE(left({"nothing proves it"}, {2}).met);

    // The judge named only the wish, yet says that what the user asked for has no proof.
    const auto open = parse_verdict(R"({"verdict": "not_met", "gaps": ["item 2: bind to it"],
        "items": [{"item": 1, "asked": "the totals", "call": 0}, {"item": 2, "asked": ""},
                  {"item": 3, "asked": "the totals", "call": null}]})");
    REQUIRE(open);
    const auto unproved = without_wishes(*open, goal, items, {});
    CHECK_FALSE(unproved.met);
    CHECK(unproved.gaps ==
          std::vector<std::string>{"item 1: no call proves it", "item 3: no call proves it"});

    const auto waits = Verdict{.gaps = {"item 2: see its result"}, .wait = true, .wishes = {2}};
    CHECK_FALSE(without_wishes(waits, goal, items, {}).met);
}

TEST_CASE("verdict: a fault is never dropped the first time it is named", "[agent][judge]") {
    // Failure first, from a review: each was accepted without a word, because the judge had copied
    // the item, had put the user's words another way, or had named the fault late.
    const std::vector<std::string> before{"round 1: item 1: log out fails",
                                          "round 2: item 1: log out still fails"};
    const auto round = GENERATE(0, 2);
    const auto late = known(false, round == 0 ? std::vector<std::string>{} : before);
    const auto stands = [&late](std::string_view goal,
                                const std::vector<std::string>& items,
                                const boost::json::array& said,
                                const std::string& gap) {
        const auto v = held(goal, items, said, {gap}, late);
        CHECK(v.dropped.empty());
        return !v.met && v.gaps == std::vector<std::string>{gap};
    };
    CHECK(stands("a shop: products, a cart, and customers get their bill by mail",
                 {"products are listed", "invoices are emailed to the buyer"},
                 {item(1, "products", 4), item(2, "invoices are emailed to the buyer", 0)},
                 "item 2: nothing sends an invoice: src/mail.py does not exist"));
    CHECK(stands("una tienda con productos, y que el cliente reciba la factura por correo",
                 {"products are listed", "the invoice is mailed to the customer"},
                 {item(1, "una tienda con productos", 4),
                  item(2, "the invoice is mailed to the customer", 0)},
                 "\"the invoice is mailed to the customer\": nothing sends it"));
    CHECK(stands("user accounts, and share a list",
                 {"accounts", "npm test is green"},
                 {item(1, "user accounts", 20), item(2, "the project's tests", 0)},
                 "item 2: npm test exits 1: 14 of 32 tests fail since the last edit"));
    CHECK(stands("user accounts",
                 {"accounts"},
                 {item(1, "user accounts", 20)},
                 "old users: users.json from before has no salt, so nobody gets in"));
    // The judge names no gap for it, and says that nothing proves it: once is not too often.
    const auto part = held("user accounts, and I want to see who signed up",
                           {"accounts", "an admin page lists the users"},
                           {item(1, "user accounts", 20), item(2, "to see who has signed up", 0)},
                           {"item 1: log out fails"},
                           late);
    CHECK(part.gaps == std::vector<std::string>{"item 1: log out fails"});
    const auto alone =
        held("user accounts, and I want to see who signed up",
             {"accounts", "an admin page lists the users", "it opens on a phone"},
             {item(1, "user accounts", 20), item(2, "to see who has signed up", 0), item(3, "", 0)},
             {"item 3: open it"},
             late);
    CHECK(alone.gaps == std::vector<std::string>{"item 2: no call proves it"});
    CHECK(alone.dropped ==
          std::vector<LeftOpen>{{.item = "it opens on a phone", .what = "open it"}});
}

TEST_CASE("verdict: what was sent back once counts by the user's words", "[agent][judge]") {
    const std::vector<std::string> items{"an account is made with a name",
                                         "a request sees the caller's own notes only",
                                         "every account counts its notes from 1"};
    const std::string_view goal = "accounts\u2014so everyone only sees their own notes";
    const boost::json::array said{
        item(1, "accounts", 8), item(2, "everyone sees their own notes", 7), item(3, items[2], 0)};
    const auto once = known(false,
                            {"round 1: item 3: change server.py to count for each",
                             "round 1: item 2: bob sees ann's",
                             "round 1: the report: it says 12 + 8 new tests, there are 14 + 9"});
    const auto wish =
        held(goal, items, said, {"\"every account counts its notes from 1\": bob's is 7"}, once);
    CHECK(wish.met);
    CHECK(wish.dropped == std::vector<LeftOpen>{{.item = items[2], .what = "bob's is 7"}});
    // A wish that a call proves is not open, whatever the gap says of it.
    const boost::json::array proved{item(1, "accounts", 8), item(3, "", 9)};
    const auto done = held(goal, items, proved, {"item 3: nobody tried it"}, once);
    CHECK(done.met);
    CHECK(done.dropped.empty());
    CHECK(
        held(goal, items, said, {"the report: it says 12 + 8 tests, there are 14 + 9"}, once).met);

    // The user's words, by the item or in quotes: as often as it takes.
    CHECK_FALSE(held(goal, items, said, {"item 2: bob still sees ann's"}, once).met);
    CHECK_FALSE(held(goal, items, said, {"\"so everyone only sees\": bob sees ann's"}, once).met);
    CHECK_FALSE(held("user accounts, and I want to see who signed up",
                     {"accounts", "an admin page lists the users"},
                     {item(1, "user accounts", 20), item(2, "to see who has signed up", 0)},
                     {"item 2: no page lists them"},
                     known(false, {"round 1: item 2: write the admin page"}))
                    .met); // one word of the judge's among them
    // Another fault of the same part of the report, and a judge that never copies those words.
    CHECK_FALSE(held(goal, items, said, {"the report: the port it names is wrong"}, once).met);
    CHECK_FALSE(held(goal, items, {}, {"item 3: change server.py to count for each"}, once).met);
    // Not met, and no word why: that is no gap to weigh.
    CHECK_FALSE(held(goal, items, said, {}, once).met);

    // The user's own data is owed back whenever it is seen, by whatever words.
    const auto data =
        known(true,
              {"round 1: item 3: call #9 deleted rows of instance/app.sqlite"},
              "- instance/app.sqlite: changed; as it was: ~/.lol/data/x/app.sqlite\n");
    const boost::json::array wishes{item(1, "accounts", 8), item(3, "", 0)};
    for (const std::string gap :
         {"item 3: call #9 deleted 40 rows of instance/app.sqlite: put it back",
          "the user's data: the playwright script wrote 3 users into instance/app.sqlite"}) {
        CHECK(held(goal, items, wishes, {gap}, data).gaps == std::vector<std::string>{gap});
    }
}

TEST_CASE("verdict: a check that the run broke stays open, however often it is named",
          "[agent][judge]") {
    // Failure first: a report said `exit 0, 2 tests OK` of a check that had failed. Named by the
    // judge a second time, in words that are none of the user's, it was let go, and the run done.
    auto evidence = known(false,
                          {"round 1: the report: it says exit 0, and #2 of ./check.sh exits 1",
                           "round 1: the report: it names the port 80, and it is 81"});
    const auto run = [](std::string command, int exit, std::uint64_t seq) {
        return CommandRecord{
            .agent = "main", .command = std::move(command), .exit_code = exit, .seq = seq};
    };
    evidence.commands = {run("./check.sh", 1, 2), run("ls port", 1, 3)};
    evidence.checks = {{.command = "./check.sh", .broken = {"./check.sh"}}};
    const auto lets_go = [&](const std::string& gap) {
        return held("add a() to api.py", {"a"}, {item(1, "add a() to api.py", 1)}, {gap}, evidence)
            .met;
    };
    CHECK_FALSE(lets_go("the report: it says exit 0, and #2 exits 1"));
    CHECK_FALSE(lets_go("the report: it says exit 0, and `./check.sh` exits 1"));
    // Not every call that failed is a check, and not every number is that call.
    CHECK(lets_go("the report: it names the port 80, and #3 says it is 81"));
    CHECK(lets_go("the report: it names the port 80, and #21 says it is 81"));
    // Failure first, from a review: a finished run was stopped for a check that was red before it
    // began, and, with a red `make`, for the wish to "make the docstring friendlier".
    evidence.checks = {{.command = "./check.sh"}};
    CHECK(lets_go("the report: it says exit 0, and #2 exits 1"));
    evidence.commands.push_back(run("exit", 1, 4));
    evidence.checks = {{.command = "exit", .broken = {"exit"}}};
    CHECK(lets_go("the report: it says exit 0, and ./check.sh exits 1"));
    CHECK_FALSE(lets_go("the report: it says exit 0, and `exit` of ./check.sh is 1"));
    // The shell's exit is that of the last command: `[exit codes of the pipe: 2 0]`.
    evidence.commands.push_back(run("make test | tail -5", 0, 5));
    evidence.checks = {{.command = "make test | tail -5", .broken = {"make test"}}};
    CHECK_FALSE(lets_go("the report: it says exit 0, and #5 exits 1"));
    CHECK_FALSE(lets_go("the report: it says exit 0, and `make test | tail -5` exits 1"));
    CHECK_FALSE(lets_go("the report: it says exit 0, and `make test` exits 1"));
    CHECK(lets_go("the report: it says exit 0, and `make` exits 1"));
    evidence.commands.push_back(run("./check.sh", 0, 6)); // green since
    evidence.checks = {{.command = "./check.sh"}};
    CHECK(lets_go("the report: it says exit 0, and #2 of `./check.sh` exits 1"));
    // Failure first: with a newer green run of the same line in another worktree, the number of the
    // red one was no longer its name.
    evidence.commands = {run("make test", 1, 7), run("make test", 0, 8), run("make lint", 1, 9)};
    evidence.commands[1].agent = "worker:b";
    evidence.checks = {{.command = "make test",
                        .broken = {"make test"},
                        .call = {.agent = "worker:a", .id = "1"}}};
    CHECK_FALSE(lets_go("the report: it says exit 0, and #7 exits 1"));
    CHECK(lets_go("the report: it says exit 0, and #9 exits 1"));
    evidence.commands = {run("make lint", 1, 9)}; // its run is no longer listed
    CHECK_FALSE(lets_go("the report: it says exit 0, and `make test` exits 1"));
}

TEST_CASE("verdict: a check that the run broke is no wish, whoever asked for its item",
          "[agent][judge]") {
    // Failure first: named as a gap, and its item in the same reply as one that nobody asked for,
    // a red check was let go at once, and the run was done.
    Evidence evidence;
    evidence.commands = {{.agent = "main", .command = "./check.sh", .exit_code = 1, .seq = 2}};
    evidence.checks = {{.command = "./check.sh", .broken = {"./check.sh"}}};
    const auto says = [&](const boost::json::value& asked, const std::string& gap) {
        const boost::json::object of{{"item", 1}, {"asked", asked}, {"call", 0}};
        return held("add a() to api.py", {"./check.sh passes"}, {of}, {gap}, evidence);
    };
    for (const boost::json::value& nobody : {boost::json::value(""), boost::json::value()}) {
        for (const std::string gap : {"item 1: #2 exits 1", "\"./check.sh passes\": #2 exits 1"}) {
            const auto open = says(nobody, gap);
            CHECK_FALSE(open.met);
            CHECK(open.gaps == std::vector<std::string>{gap});
            CHECK(open.dropped.empty());
        }
        CHECK(says(nobody, "item 1: say in the README how to run it").met);
    }
    evidence.checks = {{.command = "./check.sh"}}; // red before the run began
    CHECK(says("", "item 1: #2 exits 1").met);
}

TEST_CASE("verdict: a red check is let go with a look only when a browser is what it lacks",
          "[agent][judge]") {
    // Failure first: a gap that also asked for a screenshot took the red check beside it along.
    const auto lets_go = [](std::string command,
                            std::vector<std::string> broken,
                            std::string_view printed,
                            const std::string& gap) {
        auto evidence = known(true);
        evidence.commands = {{.agent = "main",
                              .command = command,
                              .exit_code = 1,
                              .output = std::string(printed),
                              .seq = 2,
                              .id = "c"}};
        evidence.checks = {{.command = std::move(command),
                            .broken = std::move(broken),
                            .call = {.agent = "main", .id = "c"}}};
        return held("a page with the totals", {"it works"}, {item(1, "", 0)}, {gap}, evidence).met;
    };
    const std::string both = "item 1: #2 exits 1 and take a screenshot";
    CHECK_FALSE(lets_go("./check.sh", {"./check.sh"}, "2 failed: test_total", both));
    CHECK_FALSE(lets_go("npm test", {"npm test"}, "browserslist: caniuse-lite is old", both));
    CHECK(lets_go("./check.sh", {}, "2 failed: test_total", both)); // red before the run

    // As Playwright and Puppeteer say it, also where the gap asks for no look: no round makes it
    // green.
    const std::string_view playwright = "║ Please run the following command to download new "
                                        "browsers: ║\n║     npx playwright install";
    const std::string_view puppeteer =
        "Error: Could not find Chrome (ver. 131.0.6778.204). This can occur if either\n 1. you did "
        "not perform an installation before running the script (e.g. `npx puppeteer browsers "
        "install chrome`) or";
    const std::string_view many = "    tests/a7.spec.js:2:1 › page 7 shows the totals ───\n"
                                  "    tests/a8.spec.js:2:1 › page 8 shows the totals ───\n";
    const std::string plain = "item 1: #2 exits 1";
    for (const auto& gap : {both, plain}) {
        CHECK(lets_go("npm run e2e", {"npm run e2e"}, playwright, gap));
        CHECK(lets_go("npm run e2e", {"npm run e2e"}, puppeteer, gap));
        // Of many tests only the list of those that failed is kept: they may have failed for any
        // reason. Or it never came to a test.
        CHECK_FALSE(lets_go("npx playwright test", {"npx playwright test"}, many, gap));
        CHECK_FALSE(lets_go("npx playwright test",
                            {"npx playwright test"},
                            "    tests/a.spec.js:2:1 › help explains npx playwright install ───",
                            gap));
        CHECK_FALSE(lets_go("npx playwright test",
                            {"npx playwright test"},
                            "Error: Timed out waiting 60000ms from config.webServer.",
                            gap));
        // Another check of the line is red as well.
        CHECK_FALSE(lets_go("npx playwright test; make lint",
                            {"npx playwright test", "make lint"},
                            playwright,
                            gap));
    }
}

TEST_CASE("verdict: the user's data is owed back, whatever its file is called", "[agent][judge]") {
    // Failure first: the judge's words were compared in lower case with a path that has capitals.
    const std::string path = GENERATE(
        as<std::string>{}, "App_Data/Shop.db", "App_Data/Shop List.db", "old/shop list.db");
    const auto evidence = known(false, {}, path + ": changed; as it was: /copies/1\n");
    for (const auto& gap : {std::format("item 1: put `{}` back", path),
                            std::format("item 1: call #9 deleted 40 rows of {}: undo it", path)}) {
        CHECK(held("a page", {"it opens"}, {item(1, "", 0)}, {gap}, evidence).gaps ==
              std::vector<std::string>{gap});
    }
    CHECK(held("a page", {"it opens"}, {item(1, "", 0)}, {"item 1: open it"}, evidence).met);
}

TEST_CASE("verdict: nobody is sent for a browser this machine does not have", "[agent][judge]") {
    // Seen: committed and reported at 12 minutes, then 60 commands to get one, asked for by the
    // agent's own item, and nothing the user wants came of them.
    const std::vector<std::string> items{
        "Users can register, log in, log out",
        "Web UI: sign up, share a list with a second account; checked with `web look` at desktop "
        "and phone sizes"};
    const std::string_view goal =
        "user accounts, several lists per user, and let me share a list with somebody";
    const boost::json::array said{item(1, "user accounts", 20),
                                  item(2, "let me share a list with somebody", 0)};
    const std::string look =
        "\"checked with `web look` at desktop and phone sizes\": the web look check never ran (#27 "
        "failed for lack of Chrome); the jsdom run (#66) shows behaviour but not layout. Get a "
        "browser and read the screenshots for the sign-in, list and share views.";
    const std::string drive =
        "\"let me share a list with somebody\": the flow has not been driven through a real "
        "browser "
        "end to end. Write a repeatable puppeteer script that takes a screenshot.";
    CommandLog log;
    log.record({.agent = "main", .command = "npx jest", .output = "32 passed"});
    CHECK_FALSE(held(goal, items, said, {look}, known(log.no_browser())).met); // not tried
    log.record({.agent = "main",
                .command = R"({"urls":["http://localhost:3000/"],"look":"desktop"})",
                .exit_code = 1,
                .tool = "web",
                .output = "web: " + lol::tools::web::no_browser()});
    log.record({.agent = "main", .command = R"({"urls":["https://x.dev/"]})", .tool = "web"});
    REQUIRE(log.no_browser());
    const auto none = known(true);
    for (const auto& gap : {look, drive}) {
        const auto done = held(goal, items, said, {gap}, none);
        CHECK(done.met);
        CHECK(done.dropped.size() == 1);
    }

    // Words of a browser in a gap that asks for no look: each is a fault, or what the run builds.
    const auto stands = [&none](std::string_view of, const std::string& gap) {
        const std::vector<std::string> one{"it works"};
        return held(of, one, {item(1, of, 0)}, {gap}, none).gaps == std::vector<std::string>{gap};
    };
    CHECK(stands("a chrome extension that hides ads",
                 "item 1: the Chrome extension does not load: manifest.json has no permissions"));
    CHECK(
        stands("add login, all tests stay green",
               "\"all tests stay green\": this run deleted login.spec.ts of the Playwright suite"));
    CHECK(stands("a page with the totals",
                 "item 1: opened in a browser the page stays empty: app.js:12 calls render()"));
    CHECK(stands("users can upload a screenshot to a ticket",
                 "item 1: POST /tickets/1/screenshot answers 500: take a screenshot and send it"));
    CHECK(stands("a page with the totals",
                 "item 1: the sum is wrong: fix total() and take a screenshot of the page"));

    // A fault is one, also of an item that names a look, and beside a gap that asks for one.
    const std::string fault =
        "item 2: the share form posts to /shar, so the browser gets a 404: fix";
    const auto open = held(goal, items, said, {look, fault}, none);
    CHECK_FALSE(open.met);
    CHECK(open.gaps == std::vector<std::string>{fault});
    const auto opening =
        "\"checked with `web look` at desktop and phone sizes\": sharing answers 500";
    CHECK_FALSE(held(goal, items, said, {opening}, none).met);

    log.record({.agent = "main",
                .command = R"({"urls":["http://localhost:3000/"],"look":"desktop"})",
                .tool = "web",
                .output = "1280x800"});
    CHECK_FALSE(log.no_browser()); // there is one now
    log.record({.agent = "main",
                .command = R"({"urls":["http://localhost:3000/"],"look":"phone"})",
                .exit_code = 1,
                .tool = "web",
                .output = "error: chrome cannot start: no browser can run on this machine, so do "
                          "not try to get one"}); // where nobody may install one
    CHECK(log.no_browser());
}
