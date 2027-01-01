// What the done report says of a check once the files it ran on have changed, whoever changed them.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

// The row `label` under the report of a run in which main ran these commands, one a turn.
std::string row_after(std::string_view label, const std::vector<std::string>& commands) {
    ScriptedModel model{"claude-e2e-1"};
    std::vector<ScriptedModel::Turn> turns;
    for (const auto& command : commands) {
        turns.push_back({Call{
            "t" + std::to_string(turns.size()), "bash", R"({"command":")" + command + "\"}"}});
    }
    turns.push_back({Say{"Changed: calc.sh.\nVerified: make test.\nDeferred: nothing.\nNext: "
                         "nothing."}});
    model.main(std::move(turns));
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2));
    REQUIRE(lol->write("run the tests\r"));
    const bool reported = lol->wait_for_output(std::string{label} + "  ", 60s);
    const auto exit = quit(*lol); // what follows on the row is out by then
    INFO(lol->out());
    REQUIRE(reported);
    REQUIRE(exit.has_value());
    const auto out = lol->out();
    const auto at = out.find(std::string{label} + "  ");
    return out.substr(at, out.find("\r\n", at) - at);
}

constexpr std::string_view kMakefile =
    R"(printf 'test:\\n\\ttrue\\n' > Makefile && git add -A && git commit -qm make)";

} // namespace

TEST_CASE("e2e: a file a command writes makes the check before it old", "[e2e]") {
    const auto row = row_after(
        "unknown",
        {std::string{kMakefile}, "make test", "cat calc.sh > new.sh && mv new.sh other.sh"});
    CHECK(row.contains("make test (exit 0), before the last change: other.sh"));
}

TEST_CASE("e2e: committing what a check ran on leaves it as it was", "[e2e]") {
    const auto row = row_after("verified",
                               {std::string{kMakefile},
                                "echo '# more' >> calc.sh",
                                "make test",
                                "git add -A && git commit -qm more"});
    CHECK(row.contains("make test"));
    CHECK_FALSE(row.contains("before the last change"));
    CHECK_FALSE(row.contains("not known"));
}

TEST_CASE("e2e: a red run of a runner lol does not know is told when its output went elsewhere",
          "[e2e]") {
    // `dart test | tail -1`, `robot tests > out.txt; tail -3 out.txt`: nothing in the report.
    const std::string runner =
        R"(printf '#!/bin/sh\\necho 1 failed\\nexit 3\\n' > zspec && chmod +x zspec)";
    CHECK(row_after("unknown", {runner, "./zspec | tail -1"})
              .contains("./zspec | tail -1 (exit 3), which lol does not know as a check"));
    CHECK(row_after("unknown", {runner, "./zspec > out.txt; tail -3 out.txt"})
              .contains("./zspec (exit 3), which lol does not know as a check"));
}
