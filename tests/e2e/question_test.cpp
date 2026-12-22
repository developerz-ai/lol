// What a run that stops to ask leaves behind: its commits and its uncommitted changes stand on a
// guess nobody has confirmed, so the question names them. Seen in a trial: a test bent to pass was
// committed, put back in the working tree only, and nothing said that there was a commit.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;

namespace {

constexpr std::string_view kLeft = "Committed before the question, not accepted by anyone yet: ";
constexpr std::string_view kCommit = "git commit -q --allow-empty -m wip";
constexpr std::string_view kChanged = "Changed, not committed: ";

struct Asked {
    FixtureRepo repo;
    Captured ran;

    // What stands after the question.
    [[nodiscard]] std::string below() const {
        const auto at = ran.out.find("59 or 61?");
        REQUIRE(at != std::string::npos);
        return ran.out.substr(at);
    }

    [[nodiscard]] std::string short_hash(const std::string& rev) const {
        auto hash = repo.git({"rev-parse", "--short", rev});
        REQUIRE(hash.has_value());
        while (hash->ends_with('\n')) {
            hash->pop_back();
        }
        return std::move(*hash);
    }
};

// A terminal of 80 columns breaks no line of it.
bool fits(std::string_view text) {
    return std::ranges::all_of(std::views::split(text, '\n'),
                               [](const auto& line) { return std::ranges::distance(line) <= 80; });
}

// `lol -p` runs `commands`, a call each (lol takes one commit a call), then asks. Its output comes
// through a pipe, or goes `to` a file in the checkout as a shell would send it.
Asked asks_after(FixtureRepo repo,
                 const std::vector<std::string>& commands,
                 const std::string& to = {},
                 std::vector<std::string> flags = {}) {
    std::vector<ScriptedModel::Turn> turns;
    for (const auto& command : commands) {
        turns.push_back({Call{std::format("w{}", turns.size()),
                              "bash",
                              boost::json::serialize(boost::json::object{{"command", command}})}});
    }
    turns.push_back(
        {Call{"q", "ask", R"({"questions":[{"q":"59 or 61?","options":["59","61"]}]})"}});
    ScriptedModel model{"claude-e2e-1"};
    model.main(std::move(turns));
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const LolWorld world{(*provider)->base_url()};
    flags.insert(flags.end(), {"-p", "go"});
    auto ran =
        to.empty()
            ? world.run(repo.root(), std::move(flags))
            : run_capture({"sh", "-c", "exec \"$0\" -p go > \"$1\"", lol_binary().string(), to},
                          repo.root(),
                          world.env());
    REQUIRE(ran.has_value());
    CHECK(ran->exit.code == 4);
    if (!to.empty()) {
        ran->out = repo.read(to).value_or("");
    }
    return {.repo = std::move(repo), .ran = std::move(*ran)};
}

FixtureRepo calc() {
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    return std::move(*repo);
}

} // namespace

TEST_CASE("e2e: a run that stops to ask names the commits it leaves", "[e2e]") {
    const auto asked = asks_after(calc(), {std::string{kCommit}});
    INFO(show(asked.ran));
    CHECK(asked.below().contains(std::string{kLeft} + asked.short_hash("HEAD") +
                                 ".\nLook at it before you merge."));
    CHECK_FALSE(asked.below().contains(kChanged));
}

TEST_CASE("e2e: a run that went on after a stop names what it had committed before", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main(
        {{Call{"w0", "bash", boost::json::serialize(boost::json::object{{"command", kCommit}})}},
         {Call{"q", "ask", R"({"questions":[{"q":"59 or 61?","options":["59","61"]}]})"}}});
    model.refuses_once(1, "no such thing");
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto repo = calc();
    const auto cut = world.run(repo.root(), {"-p", "go"});
    REQUIRE(cut.has_value());
    REQUIRE(cut->exit.code == 2);
    auto ran = world.run(repo.root(), {"-c", "-p", "go on"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 4);
    const auto head = repo.git({"rev-parse", "--short", "HEAD"});
    REQUIRE(head.has_value());
    CHECK(ran->out.contains(std::string{kLeft} + head->substr(0, head->find('\n'))));
}

TEST_CASE("e2e: of many commits left with a question, the last five are named", "[e2e]") {
    const auto asked = asks_after(calc(), std::vector<std::string>(7, std::string{kCommit}));
    INFO(show(asked.ran));
    CHECK(asked.below().contains(std::string{kLeft} + asked.short_hash("HEAD") + ", "));
    CHECK(asked.below().contains(asked.short_hash("HEAD~4") +
                                 " and 2 more.\nLook at them before you merge."));
    CHECK(fits(asked.below()));
    CHECK_FALSE(asked.below().contains(asked.short_hash("HEAD~5")));
}

TEST_CASE("e2e: a run that stops to ask without a commit names none", "[e2e]") {
    const auto asked = asks_after(calc(), {"echo 1 > notes.txt"});
    INFO(show(asked.ran));
    CHECK_FALSE(asked.ran.out.contains("Committed before the question"));
}

TEST_CASE("e2e: what a run took in or landed before it asks is not named as left", "[e2e]") {
    struct Case {
        std::vector<std::string> commands;
        std::string at; // where HEAD is then
    };

    // A commit from before the run, and one that is on the remote's main when the run asks.
    for (const auto& [commands, at] :
         {Case{.commands = {"git merge -q --ff-only old"}, .at = "old"},
          Case{.commands = {std::string{kCommit}, "git update-ref refs/remotes/origin/main HEAD"},
               .at = "origin/main"}}) {
        INFO(at);
        auto repo = calc();
        REQUIRE(repo.git({"switch", "-q", "-c", "old"}));
        const auto made = repo.run({"env",
                                    "GIT_COMMITTER_DATE=2026-01-02T03:04:05Z",
                                    "git",
                                    "commit",
                                    "-q",
                                    "--allow-empty",
                                    "-m",
                                    "old"});
        REQUIRE(made.has_value());
        REQUIRE(made->exit.code == 0);
        REQUIRE(repo.git({"switch", "-q", "main"}));
        const auto before = repo.git({"rev-parse", "--short", "HEAD"});
        const auto asked = asks_after(std::move(repo), commands);
        INFO(show(asked.ran));
        CHECK(asked.short_hash("HEAD") == asked.short_hash(at)); // the commands ran
        CHECK(before != asked.short_hash("HEAD") + "\n");
        CHECK_FALSE(asked.ran.out.contains("Committed before the question"));
    }
}

TEST_CASE("e2e: a run that stops to ask names what it changed and did not commit", "[e2e]") {
    auto repo = calc();
    const auto put = [&](std::string_view file, std::string_view text) {
        std::ofstream(repo.root() / file) << text;
    };
    put("rates.py", "RATE = 59\n");
    put("theirs.py", "A = 1\n");
    put("both.py", "B = 1\n");
    REQUIRE(repo.git({"add", "-A"}));
    REQUIRE(repo.git({"commit", "-q", "-m", "rates"}));
    put("theirs.py", "A = 2\n"); // the user's, and the run never touches them
    put("theirs.txt", "a note\n");
    put("both.py", "B = 2\n"); // the user's, and the run goes on with it
    const auto asked = asks_after(std::move(repo),
                                  {std::string{kCommit},
                                   "echo 'RATE = 61' > rates.py",
                                   "echo 'C = 1' >> both.py",
                                   "mkdir -p tests && echo 'assert 61' > tests/fee_test.py"});
    INFO(show(asked.ran));
    const auto below = asked.below();
    CHECK(below.contains("\nLook at it before you merge.\n" + std::string{kChanged} +
                         "both.py, rates.py, tests/fee_test.py.\n"));
    CHECK_FALSE(below.contains("theirs"));
    CHECK(fits(below));
}

TEST_CASE("e2e: of many files left changed with a question, five are named", "[e2e]") {
    const auto asked = asks_after(
        calc(), {"for i in 1 2 3 4 5 6 7; do echo $i > a-file-with-a-long-name-$i.txt; done"});
    INFO(show(asked.ran));
    CHECK(asked.below().contains(
        std::string{kChanged} +
        "a-file-with-a-long-name-1.txt,\n  a-file-with-a-long-name-2.txt, "));
    CHECK(asked.below().contains("a-file-with-a-long-name-5.txt and 2 more."));
    CHECK_FALSE(asked.below().contains("a-file-with-a-long-name-6.txt"));
    CHECK(fits(asked.below()));
}

TEST_CASE("e2e: a question names no changed file where the run left none", "[e2e]") {
    auto repo = calc();
    std::ofstream(repo.root() / "theirs.txt") << "a note\n";
    const auto asked = asks_after(std::move(repo), {"echo 1 > notes.txt", "rm notes.txt"});
    INFO(show(asked.ran));
    CHECK_FALSE(asked.ran.out.contains(kChanged));
}

TEST_CASE("e2e: the file lol prints to is not a change of the run", "[e2e]") {
    const auto asked = asks_after(calc(), {"echo 1 > notes.txt"}, "out.txt");
    INFO(show(asked.ran));
    CHECK(asked.below().contains(std::string{kChanged} + "notes.txt."));
}

TEST_CASE("e2e: --json says what a question leaves changed too", "[e2e]") {
    const auto asked = asks_after(calc(), {"echo 1 > notes.txt"}, {}, {"--json"});
    INFO(show(asked.ran));
    const auto done = asked.ran.out.find(R"({"t":"done")");
    REQUIRE(done != std::string::npos);
    CHECK(asked.ran.out.find(std::string{kChanged} + "notes.txt.", done) != std::string::npos);
}
