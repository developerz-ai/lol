// What a run that stops to ask leaves behind: its commits stand on a guess nobody has confirmed, so
// the question names them. Seen in a trial: a test bent to pass was committed, put back in the
// working tree only, and nothing said that there was a commit.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;

namespace {

constexpr std::string_view kLeft = "Committed before the question, not accepted by anyone yet: ";
constexpr std::string_view kCommit = "git commit -q --allow-empty -m wip";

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

// `lol -p` runs `commands`, a call each (lol takes one commit a call), then asks.
Asked asks_after(FixtureRepo repo, const std::vector<std::string>& commands) {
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
    auto ran = world.run(repo.root(), {"-p", "go"});
    REQUIRE(ran.has_value());
    CHECK(ran->exit.code == 4);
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
                                 ". Look at it before you merge."));
}

TEST_CASE("e2e: of many commits left with a question, the last five are named", "[e2e]") {
    const auto asked = asks_after(calc(), std::vector<std::string>(7, std::string{kCommit}));
    INFO(show(asked.ran));
    CHECK(asked.below().contains(std::string{kLeft} + asked.short_hash("HEAD") + ", "));
    CHECK(asked.below().contains(asked.short_hash("HEAD~4") +
                                 " and 2 more. Look at them before you merge."));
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
