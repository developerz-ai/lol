#include "lol/agent/change_shown.hpp"
#include "lol/agent/judge.hpp"
#include "lol/tools/web/look.hpp"

#include "support/agent_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What the judge is shown of the work itself, and that it holds a run to the user's words.
namespace {

using namespace lol::agent;
using namespace lol::agent::test;

// The harness's shell, for real, in a checkout of its own.
class GitShell final : public Shell {
public:
    asio::awaitable<std::expected<ShellResult, std::string>> run(std::string command,
                                                                 fs::path cwd) override {
        co_return run_sh(cwd, command);
    }
};

struct Checkout {
    TempDir dir;
    GitShell shell;
    std::string start;

    Checkout() {
        dir.write("server.py", "def load():\n    return []\n");
        dir.write("tests/test_server.py",
                  "def test_load():\n    assert load() == []\n\n\ndef test_old():\n    pass\n");
        sh("git init -q && git config core.excludesFile /dev/null && git config user.email t@t && "
           "git config user.name t && git add -A && "
           "git commit -qm base");
        start = sh("git rev-parse HEAD").substr(0, 40);
    }

    std::string sh(const std::string& command) const {
        const auto ran = run_sh(dir.path(), command);
        REQUIRE(ran.exit_code == 0);
        return ran.output;
    }

    Evidence collect(lol::guards::UserWork mine = {}) {
        CommandLog log;
        return run_co(
            [](Checkout& c,
               CommandLog& l,
               lol::guards::UserWork work) -> asio::awaitable<Evidence> {
                EvidenceCollector ev(c.shell, c.dir.path(), c.start, std::move(work));
                co_return co_await ev.collect("done", l, "goal");
            },
            *this,
            log,
            mine);
    }
};

} // namespace

TEST_CASE("evidence: the judge reads what the run changed, new tests by name", "[agent][judge]") {
    Checkout repo;
    repo.dir.write("server.py", "def load():\n    return []\n\n\ndef claim_old(me):\n    pass\n");
    repo.dir.write("tests/test_server.py",
                   "def test_load():\n    assert load() == []\n\n\ndef test_old():\n    pass\n\n\n"
                   "def test_claim():\n    assert claim_old('ann') is None\n" +
                       std::string(2000, '#') + "\n");
    repo.sh("git commit -qam work");
    repo.dir.write("tests/test_new.py", "def test_run():\n    sh('python3 server.py')\n");
    repo.dir.write("page.html", "<h1>Notes</h1>\n");
    const auto text = repo.collect().render();
    INFO(text);
    CHECK(text.contains("--- server.py\n  | @@ "));
    CHECK(text.contains("  | +def claim_old(me):\n"));
    CHECK(text.contains("--- tests/test_server.py: 1 test added: test_claim\n"));
    CHECK_FALSE(text.contains("claim_old('ann')"));
    CHECK(text.contains("  | +    sh('python3 server.py')\n")); // short: how it goes in is seen
    CHECK(text.contains("--- page.html (new)\n"));
    CHECK(text.contains("  | +<h1>Notes</h1>\n"));
}

TEST_CASE("evidence: a call that does not look at the tree is never stale, nor news once more",
          "[agent][judge]") {
    CommandLog log;
    const auto page = [&log] {
        log.record({.agent = "main",
                    .command = R"({"url":"https://example.com/spec"})",
                    .epoch = log.epoch(),
                    .of_tree = false,
                    .tool = "web",
                    .output = "a feed has a version"});
    };
    page();
    log.record({"main", "make test", 0, log.epoch()});
    const auto facts = log.facts();
    log.note_change();
    page();
    CHECK(log.facts() == facts);
    REQUIRE(log.prove("the version is right", 1) == CommandLog::Proved::first);

    Evidence ev;
    ev.commands = log.shown(kEvidenceCommands);
    ev.proofs = log.proofs();
    ev.epoch = log.epoch();
    const auto text = ev.render();
    CHECK(text.contains("make test → exit 0 (stale: files were edited after it ran)"));
    CHECK(text.contains("- #1 [main] web {\"url\":\"https://example.com/spec\"} → ok\n"));
    CHECK(text.contains(
        "- item \"the version is right\": #1 [main] web {\"url\":\"https://example.com/spec\"} "
        "→ ok\n"));
}

// Seen: "rows untouched" in a report, after the run had added and deleted rows in the user's own
// database. git ignores it, so no diff shows that.
TEST_CASE("evidence: a data file that changed is shown to the judge, and is a new fact",
          "[agent][judge]") {
    Evidence ev;
    const auto before = ev.fingerprint();
    CHECK_FALSE(ev.render().contains("Data files"));
    ev.data = "data/todo.db";
    CHECK(ev.render().contains("\nData files in the checkout, also ones git ignores, that changed "
                               "while the run worked (lol compared them):\ndata/todo.db\n"));
    CHECK(ev.fingerprint() != before);
}

// Seen: "no remote, nothing to push" in a report, one commit ahead of origin/main, and met.
TEST_CASE("evidence: a commit that no remote has is shown to the judge, and is a new fact",
          "[agent][judge]") {
    Evidence ev;
    const auto before = ev.fingerprint();
    ev.unpushed = "Committed, not pushed: 04af8fc (main, origin).";
    CHECK(ev.render().contains("\nCommitted, not pushed: 04af8fc (main, origin).\n"));
    CHECK(ev.fingerprint() != before);
}

// Seen: "no call looked at CI after the push" of a run whose origin was a directory. It then
// reported a green CI that nothing had shown.
TEST_CASE("evidence: a remote that no forge serves is said, so nobody looks for its CI",
          "[agent][judge]") {
    Checkout repo;
    CommandLog log;
    log.record({"main", "git push origin main", 0});
    const auto states = [&] {
        return run_co(
                   [](Checkout& c, CommandLog& l) -> asio::awaitable<Evidence> {
                       EvidenceCollector ev(c.shell, c.dir.path(), c.start);
                       co_return co_await ev.collect("done", l, "goal");
                   },
                   repo,
                   log)
            .pr_states;
    };
    CHECK(states() == "none: this repository has no remote, so there is no PR and no CI");
    repo.sh("git remote add origin ../origin.git");
    CHECK(states() == "none: origin is a repository by path, so there is no PR and no CI");
}

TEST_CASE("evidence: a forge that does not answer is unavailable, never no forge",
          "[agent][judge]") {
    const TempDir dir;
    FakeShell shell;
    shell.on("git diff", 0, "");
    shell.on("git status", 0, "");
    shell.on("command -v gh", 1, "error connecting to api.github.com\n");
    shell.on("git remote -v", 0, "origin\thttps://github.com/acme/app.git (fetch)\n");
    CommandLog log;
    log.record({"main", "git push origin main", 0});
    const auto ev = run_co(
        [](FakeShell& sh, const TempDir& d, CommandLog& l) -> asio::awaitable<Evidence> {
            EvidenceCollector c(sh, d.path(), "abc");
            co_return co_await c.collect("done", l, "goal");
        },
        shell,
        dir,
        log);
    CHECK(ev.pr_states == "unavailable: exit 1: error connecting to api.github.com");
}

TEST_CASE("evidence: the user's own uncommitted work is not shown as the run's change",
          "[agent][judge]") {
    Checkout repo;
    repo.dir.write("notes.txt", "my own words\n");
    lol::guards::UserWork mine;
    mine.root = repo.dir.path();
    mine.files.push_back({.path = "notes.txt", .hash = std::nullopt});
    repo.dir.write("run.txt", "the run's\n");
    const auto text = repo.collect(std::move(mine)).render();
    INFO(text);
    CHECK(text.contains("the run's"));
    CHECK_FALSE(text.contains("my own words"));
}

TEST_CASE("evidence: a file there is no room for is named, never cut", "[agent][judge]") {
    const auto big = new_file_diff("big.js", std::string(3000, 'x') + "\n");
    const auto small = new_file_diff("small.js", "let a;\n");
    const auto shown = change_shown(big + small, 1000);
    CHECK(shown.contains("--- big.js (new): left out, no room\n"));
    CHECK_FALSE(shown.contains("xxx"));
    CHECK(shown.contains("--- small.js (new)\n"));
    CHECK(shown.contains("  | +let a;\n"));

    Checkout repo; // a big change asks git for no more than there is room for
    std::string lines;
    for (int i = 0; i < 20'000; ++i) {
        lines += "line\n";
    }
    repo.dir.write("server.py", lines);
    repo.dir.write("huge.txt", lines);
    repo.dir.write("data.bin", std::string("a\0b", 3));
    const auto ev = repo.collect();
    CHECK(ev.change.contains("--- server.py: left out, no room\n"));
    CHECK(ev.change.contains("--- huge.txt (new): left out, no room\n"));
    CHECK(ev.change.contains("--- data.bin (new) (binary)\n"));
    CHECK(ev.change.size() < 500);
}

TEST_CASE("evidence: a long write is a path, not a piece of its text", "[agent][judge]") {
    CommandLog log;
    const auto args = [](std::string text) {
        return boost::json::serialize(
            boost::json::object{{"content", std::move(text)}, {"path", "tests/test_a.py"}});
    };
    log.record({.agent = "main", .command = args(std::string(5000, 'x')), .tool = "write"});
    log.record({.agent = "main", .command = args("x = 1"), .tool = "write"});
    const auto kept = log.last(2);
    CHECK(kept.at(0).command == "tests/test_a.py");
    CHECK(kept.at(1).command == args("x = 1")); // short: whole
}

TEST_CASE("evidence: a copy that lol shortened says that it is lol's", "[agent][judge]") {
    // A judge took the cut for the agent's: "read all of big.txt: the output was cut".
    CHECK(excerpt("read", std::string(5000, 'x'))
              .ends_with("\n[lol shortened this copy: the first 1200 of 5000 bytes]"));
    CHECK(excerpt("bash", std::string(5000, 'x'))
              .starts_with("[lol shortened this copy: the last 1200 of 5000 bytes]\n"));
    CHECK(Evidence{}.render().contains("the agent had all of it"));
}

TEST_CASE("evidence: a fact about the tree a check ran on wins over the change epoch",
          "[agent][judge]") {
    using Tree = CheckFact::Tree;
    Evidence ev;
    ev.epoch = 2;
    const auto ran = [](std::string command, std::uint64_t epoch) {
        return CommandRecord{.agent = "main", .command = std::move(command), .epoch = epoch};
    };
    ev.commands = {ran("make test", 0),
                   ran("make test", 1),
                   ran("make lint", 2),
                   ran("make e2e", 2),
                   ran("make docs", 1)};
    ev.checks = {{.command = "make test", .tree = Tree::same},
                 {.command = "make lint", .tree = Tree::changed, .detail = "a.cpp, b.cpp"},
                 {.command = "make e2e", .tree = Tree::unknown, .detail = "git did not answer"}};
    const auto text = ev.render();
    INFO(text);
    const std::string_view stale = " (stale: files were edited after it ran)\n";
    CHECK(text.contains(std::format("make test → exit 0{}- [main] make test → exit 0 (on the files "
                                    "as they are now)\n",
                                    stale))); // the newest run of it is meant
    CHECK(text.contains("make lint → exit 0 (stale: changed since: a.cpp, b.cpp)\n"));
    CHECK(text.contains("make e2e → exit 0 (not known whether the files are the same: git did not "
                        "answer)\n"));
    CHECK(text.contains(std::format("make docs → exit 0{}", stale)));
}

TEST_CASE("evidence: a check that went to the background is its command's newest run",
          "[agent][judge]") {
    // Green, an edit, the same check again in the background: the first exit is no news of today.
    const auto [older, newer, exit] =
        GENERATE(table<std::string, std::string, int>({{"bash", "bash (no exit code)", 0},
                                                       {"bash (no exit code)", "bash", 0},
                                                       {"bash", "bash", 1}}));
    Evidence ev;
    ev.epoch = 1;
    ev.commands = {{.agent = "main", .command = "make test", .exit_code = exit, .tool = older},
                   {.agent = "main", .command = "make test", .epoch = 1, .tool = newer}};
    ev.checks = {{.command = "make test", .tree = CheckFact::Tree::same}};
    const auto text = ev.render();
    INFO(text);
    const auto first = text.substr(0, text.find('\n', text.find("make test")));
    CHECK(first.ends_with(" (stale: files were edited after it ran)"));
    const auto rest = text.substr(first.size() + 1);
    CHECK(rest.substr(0, rest.find('\n')).ends_with(" (on the files as they are now)"));
}

TEST_CASE("evidence: a .env file never goes to the judge", "[agent][judge]") {
    // Seen in review: `vercel env pull .env.local`, not ignored, went to another provider whole.
    Checkout repo;
    repo.dir.write("web/.env", "OLD=1\n");
    repo.sh("git add -A && git commit -qm env");
    repo.start = repo.sh("git rev-parse HEAD").substr(0, 40);
    repo.dir.write("web/.env", "OLD=1\nTOKEN=tracked-secret\n");
    repo.dir.write(".env.local", "DATABASE_URL=postgres://app:new-secret@db/app\n");
    repo.dir.write(".env.example", "TOKEN=put-yours-here\n");
    const auto ev = repo.collect();
    INFO(ev.change);
    CHECK_FALSE(ev.render().contains("-secret"));
    CHECK(ev.change.contains("--- web/.env: left out, it may hold secrets\n"));
    CHECK(ev.change.contains("--- .env.local: left out, it may hold secrets\n"));
    CHECK(ev.change.contains("put-yours-here")); // a sample is for everybody

    CommandLog log;
    log.record({.agent = "main",
                .command = R"({"path":"web/.env","content":"TOKEN=short-secret"})",
                .tool = "write"});
    CHECK(log.last(1).at(0).command == "web/.env");
    // By the name another harness gives the argument, and what a read of it printed.
    log.record({.agent = "main",
                .command = R"({"file_path":".env","content":"TOKEN=short-secret"})",
                .tool = "write"});
    CHECK_FALSE(log.last(1).at(0).command.contains("secret\""));
    log.record({.agent = "main",
                .command = R"({"path":".env"})",
                .tool = "read",
                .output = "1 TOKEN=short-secret"});
    CHECK_FALSE(log.last(1).at(0).output.contains("short-secret"));
}

TEST_CASE("evidence: big new files do not push a small edit out", "[agent][judge]") {
    Checkout repo;
    std::string text;
    while (text.size() < 12'000) {
        text += "some line of a new file\n";
    }
    for (int i = 0; i < 5; ++i) {
        repo.dir.write(std::format("new{}.py", i), text);
    }
    repo.dir.write("a_small.py", "x = 1\n");
    repo.dir.write("server.py", "def load():\n    return everybody()\n");
    const auto ev = repo.collect();
    INFO(ev.change);
    CHECK(ev.change.contains("  | +    return everybody()\n"));
    CHECK(ev.change.contains("  | +x = 1\n"));
    CHECK(ev.change.contains("some line of a new file")); // what room is left is used
    CHECK(ev.change.contains("--- new4.py (new): left out, no room\n"));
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

namespace {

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

TEST_CASE("evidence: a long diff of one test hides no other", "[agent][judge]") {
    // Seen: four test files deleted, the first 6 KB long, and the run was told that git does not
    // show how the other three were.
    Checkout repo;
    const std::vector<std::string> files{"tests/test_a.py", "tests/test_b.py", "tests/test_c.py"};
    std::string lines;
    while (lines.size() < 7'000) {
        lines += "    assert load() == []\n";
    }
    for (const auto& file : files) {
        repo.dir.write(file, std::format("def test_of_{}():\n{}", file.substr(11, 1), lines));
    }
    repo.sh("git add -A && git commit -qm tests");
    repo.start = repo.sh("git rev-parse HEAD").substr(0, 40);
    repo.sh("git rm -q tests/test_a.py tests/test_b.py tests/test_c.py");
    const auto diff = run_co(
        [](Checkout& c, std::vector<std::string> of) -> asio::awaitable<std::string> {
            EvidenceCollector ev(c.shell, c.dir.path(), c.start);
            co_return co_await ev.diff_of(std::move(of));
        },
        repo,
        files);
    for (const auto* const name : {"a", "b", "c"}) {
        CHECK(diff.contains(
            std::format("diff --git a/tests/test_{0}.py b/tests/test_{0}.py\n", name)));
        CHECK(diff.contains(std::format("-def test_of_{}():\n", name)));
    }
    CHECK(diff.size() < 19'000);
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
