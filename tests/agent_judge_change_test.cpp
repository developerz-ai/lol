#include "lol/agent/bent.hpp"
#include "lol/agent/change_shown.hpp"
#include "lol/agent/judge.hpp"
#include "lol/tools/web/look.hpp"

#include "support/agent_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <format>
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
        const auto id = std::format("{} at {}", command, epoch);
        return CommandRecord{
            .agent = "main", .command = std::move(command), .epoch = epoch, .id = id};
    };
    ev.commands = {ran("make test", 0),
                   ran("make test", 1),
                   ran("make lint", 2),
                   ran("make e2e", 2),
                   ran("make docs", 1)};
    ev.checks = {{.command = "make test",
                  .tree = Tree::same,
                  .call = {.agent = "main", .id = "make test at 1"}},
                 {.command = "make lint",
                  .tree = Tree::changed,
                  .detail = "a.cpp, b.cpp",
                  .call = {.agent = "main", .id = "make lint at 2"}},
                 {.command = "make e2e",
                  .tree = Tree::unknown,
                  .detail = "git did not answer",
                  .call = {.agent = "main", .id = "make e2e at 2"}}};
    const auto text = ev.render();
    INFO(text);
    const std::string_view stale = " (stale: files were edited after it ran)\n";
    CHECK(text.contains(std::format("make test → exit 0{}- [main] make test → exit 0 (on the files "
                                    "as they are now)\n",
                                    stale)));
    CHECK(text.contains("make lint → exit 0 (stale: changed since: a.cpp, b.cpp)\n"));
    CHECK(text.contains("make e2e → exit 0 (not known whether the files are the same: git did not "
                        "answer)\n"));
    CHECK(text.contains(std::format("make docs → exit 0{}", stale)));
}

TEST_CASE("evidence: what is known of a check's files is on the row of its own run",
          "[agent][judge]") {
    // Failure first: it went to the newest run of the line, whoever's that was and whether or not
    // it had ended.
    using Tree = CheckFact::Tree;
    const std::string now = " (on the files as they are now)";
    const std::string old = " (stale: changed since: a.cpp)";
    const auto ran = [](std::string agent, std::string id, std::string tool = "bash") {
        return CommandRecord{.agent = std::move(agent),
                             .command = "make a && make b",
                             .tool = std::move(tool),
                             .id = std::move(id)};
    };
    const auto of = [](std::string agent, std::string id, Tree tree) {
        return CheckFact{.command = "make a && make b",
                         .tree = tree,
                         .detail = tree == Tree::same ? "" : "a.cpp",
                         .call = {.agent = std::move(agent), .id = std::move(id)}};
    };
    // What stands behind the exit on each row, in order.
    const auto marks = [](std::vector<CommandRecord> calls, std::vector<CheckFact> checks) {
        Evidence ev;
        ev.commands = std::move(calls);
        ev.checks = std::move(checks);
        std::vector<std::string> out;
        const auto text = ev.render();
        constexpr std::string_view kRow = "make a && make b → ";
        for (auto at = text.find(kRow); at != text.npos; at = text.find(kRow, at + 1)) {
            const auto row = text.substr(at, text.find('\n', at) - at);
            const auto mark = row.find(" (");
            out.push_back(mark == row.npos ? "" : row.substr(mark));
        }
        return out;
    };
    using Marks = std::vector<std::string>;

    // Two worktrees, in whichever order the facts come.
    const std::vector<CommandRecord> two{ran("worker:a", "1"), ran("worker:b", "1")};
    const auto a_old = of("worker:a", "1", Tree::changed);
    const auto b_now = of("worker:b", "1", Tree::same);
    CHECK(marks(two, {a_old, b_now}) == Marks{old, now});
    CHECK(marks(two, {b_now, a_old}) == Marks{old, now});
    CHECK(marks(two, {of("worker:a", "1", Tree::same), of("worker:b", "1", Tree::changed)}) ==
          Marks{now, old});

    // The second stopped at `make a`, so `make b` still stands from the first: each its own.
    const std::vector<CommandRecord> again{ran("main", "1"), ran("main", "2")};
    CHECK(marks(again, {of("main", "1", Tree::changed), of("main", "2", Tree::same)}) ==
          Marks{old, now});
    CHECK(marks(again, {of("main", "1", Tree::same), of("main", "2", Tree::changed)}) ==
          Marks{now, old});

    // Again in the background, with no result yet: what the older one said is not current.
    const std::vector<CommandRecord> behind{ran("main", "1"),
                                            ran("main", "2", "bash (no exit code)")};
    CHECK(marks(behind, {of("main", "1", Tree::same)}) == Marks{"", ""});
    CHECK(marks(behind, {of("main", "1", Tree::changed)}) == Marks{old, ""});
    CHECK(marks({behind[1], behind[0]}, {of("main", "1", Tree::same)}) == Marks{"", now});
    // Once that one has ended there is a fact of it, by the call that began it. Failure first: it
    // was on no row, and the run counted as one of which nothing is known.
    CHECK(marks(behind, {of("main", "2", Tree::same)}) == Marks{"", now});
    CHECK(marks(behind, {of("main", "2", Tree::changed)}) == Marks{"", old});
    CHECK(marks(behind, {of("main", "1", Tree::same), of("main", "2", Tree::same)}) ==
          Marks{now, now});

    // Its run is not listed, or nobody knows which one it is: no other row speaks for it.
    CHECK(marks(two, {of("main", "9", Tree::same)}) == Marks{"", ""});
    CHECK(marks(two, {of("", "", Tree::same)}) == Marks{"", ""});
    // An id that a provider counts anew in each reply.
    CHECK(marks({ran("main", "1"), ran("main", "1")}, {of("main", "1", Tree::same)}) ==
          Marks{"", now});
    // Then the fact may be of the older one, with the newer still at work in the background.
    const auto alike = ran("main", "1", "bash (no exit code)");
    CHECK(marks({ran("main", "1"), alike}, {of("main", "1", Tree::same)}) == Marks{"", ""});
    CHECK(marks({alike, alike}, {of("main", "1", Tree::same)}) == Marks{"", ""});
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

TEST_CASE("evidence: a long diff is cut through no key", "[agent][judge]") {
    Checkout repo;
    repo.dir.write("tests/test_a.py", "x = 1\n");
    repo.sh("git add -A && git commit -qm tests");
    repo.start = repo.sh("git rev-parse HEAD").substr(0, 40);
    for (std::size_t at = 0; at <= kFakeKey.size(); at += 3) {
        CAPTURE(at);
        repo.dir.write("tests/test_a.py", "x = \"" + keys_from(at, 9000) + "\"\n");
        const auto diff = run_co(
            [](Checkout& c) -> asio::awaitable<std::string> {
                EvidenceCollector ev(c.shell, c.dir.path(), c.start);
                co_return co_await ev.diff_of({"tests/test_a.py"}, fake_keys());
            },
            repo);
        CHECK(diff.contains("\n[cut]\n"));
        CHECK_FALSE(holds_part_of_key(diff));
    }
}

TEST_CASE("evidence: a private key's header in one file's diff takes no other file with it",
          "[agent][judge]") {
    // Failure first: from the header on all was a key's, to the END line of another file or to the
    // end of the diff.
    Checkout repo;
    const std::vector<std::string> files{"tests/test_a.py", "tests/test_b.py", "tests/test_c.py"};
    for (const auto& file : files) {
        repo.dir.write(file, "x = 1\n");
    }
    repo.sh("git add -A && git commit -qm tests");
    repo.start = repo.sh("git rev-parse HEAD").substr(0, 40);
    for (const std::size_t before_end : {100U, 2000U, 15'000U}) {
        CAPTURE(before_end);
        repo.dir.write(files[0],
                       std::format("k = \"{}\"\nof_a = 2\n{}", kPemBegin, plain_lines(before_end)));
        repo.dir.write(files[1], "of_b = 2\n");
        // A key that the cut of its file's share falls into.
        repo.dir.write(files[2],
                       std::format("{}k = \"\"\"{}\n{}\"\"\"\nend = \"-----END OF IT-----\"\n",
                                   plain_lines(5000),
                                   kPemBegin,
                                   pem_body(1700)));
        const auto diff = run_co(
            [](Checkout& c, std::vector<std::string> of) -> asio::awaitable<std::string> {
                EvidenceCollector ev(c.shell, c.dir.path(), c.start);
                co_return co_await ev.diff_of(std::move(of), fake_keys());
            },
            repo,
            files);
        CHECK(diff.contains("+of_a = 2\n"));
        CHECK(diff.contains("+of_b = 2\n"));
        CHECK(diff.contains("+LAST-LINE\n")); // of the third, in front of its key
        CHECK_FALSE(holds_part_of_pem(diff));
    }
}

TEST_CASE("judge: asked about changed tests, it reads all of them behind a private key's header",
          "[agent][judge]") {
    // Failure first: each file was scrubbed by itself, and then the question once more. From the
    // header in the first one on, all was a key's to an END line in the third: `t.Skip()` was gone.
    Checkout repo;
    const std::vector<std::string> files{"a_test.go", "b_test.go", "c_test.go"};
    for (const auto& file : files) {
        repo.dir.write(file, "package a\n");
    }
    repo.sh("git add -A && git commit -qm tests");
    repo.start = repo.sh("git rev-parse HEAD").substr(0, 40);
    const std::string last = GENERATE("var end = \"-----END PRIVATE KEY-----\"",
                                      "var end = \"-----END CERTIFICATE-----\"",
                                      "func TestParsePKCS8PrivateKey(t *testing.T) {}");
    CAPTURE(last);
    repo.dir.write(files[0], std::format("package a\nvar head = \"{}\"\n", kPemBegin));
    repo.dir.write(files[1], "package a\nfunc TestB(t *testing.T) { t.Skip() }\n");
    repo.dir.write(files[2], std::format("package a\n{}\n", last));
    FakeProvider model;
    model.push(say("{}"));
    const auto answered = run_co(
        [](Checkout& c, std::vector<std::string> of, FakeProvider& m) -> asio::awaitable<bool> {
            EvidenceCollector ev(c.shell, c.dir.path(), c.start);
            const auto diff = co_await ev.diff_of(std::move(of));
            Judge judge(m, "j", "", [](std::string_view text) {
                return lol::config::scrubbed(text, nullptr);
            });
            const auto said = co_await judge.ask(bent_question("make them pass", "", diff));
            co_return said.has_value();
        },
        repo,
        files,
        model);
    CHECK(answered);
    const auto asked = last_text(model.requests().at(0));
    INFO(asked);
    CHECK(asked.contains("+var head = \"«the header of a private key»\"\n"));
    CHECK(asked.contains("+func TestB(t *testing.T) { t.Skip() }\n"));
    CHECK(asked.contains(std::format("+{}\n", last)));
    CHECK(asked.contains("Answer with JSON only"));
}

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
