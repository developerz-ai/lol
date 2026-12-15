#include "lol/cli.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string_view>
#include <variant>
#include <vector>

namespace {

using Args = std::vector<std::string_view>;

lol::cli::Run run_of(const Args& args) {
    auto parsed = lol::cli::parse(args);
    REQUIRE(parsed.has_value());
    REQUIRE(std::holds_alternative<lol::cli::Run>(*parsed));
    return std::get<lol::cli::Run>(*parsed);
}

} // namespace

TEST_CASE("cli: bad arguments are errors", "[cli]") {
    using lol::cli::parse;
    CHECK_FALSE(parse(Args{"--nope"}).has_value());
    CHECK_FALSE(parse(Args{"-m"}).has_value());
    CHECK_FALSE(parse(Args{"--json", "hi"}).has_value());
}

TEST_CASE("cli: --json requires -p", "[cli]") {
    using lol::cli::parse;

    // --json without -p should fail
    CHECK_FALSE(parse(Args{"--json"}).has_value());
    CHECK_FALSE(parse(Args{"--json", "prompt"}).has_value());

    // --json with -p should succeed
    auto result = parse(Args{"-p", "--json", "prompt"});
    REQUIRE(result.has_value());
    REQUIRE(std::holds_alternative<lol::cli::Run>(*result));
    const auto& run = std::get<lol::cli::Run>(*result);
    CHECK(run.headless);
    CHECK(run.json);
    CHECK(run.prompt == "prompt");
}

TEST_CASE("cli: subcommands and info flags", "[cli]") {
    using namespace lol::cli;
    CHECK(std::holds_alternative<Version>(*parse(Args{"-v"})));
    CHECK(std::holds_alternative<Help>(*parse(Args{"-h"})));
    CHECK(std::holds_alternative<Init>(*parse(Args{"init"})));
    CHECK(std::holds_alternative<Update>(*parse(Args{"update"})));

    const auto models = parse(Args{"models", "work"});
    REQUIRE(models.has_value());
    REQUIRE(std::holds_alternative<Models>(*models));
    CHECK(std::get<Models>(*models).profile == "work");
}

TEST_CASE("cli: a run takes flags and joins the prompt", "[cli]") {
    const auto run = run_of({"-p", "-m", "kimi", "fix", "the", "flaky", "test"});
    CHECK(run.headless);
    CHECK(run.model == "kimi");
    CHECK(run.prompt == "fix the flaky test");
    CHECK(run_of({"--", "-v", "is", "a", "word"}).prompt == "-v is a word");
    CHECK(run_of({"-w", "wt1"}).worktree == "wt1");
}

TEST_CASE("cli: resume flags", "[cli]") {
    CHECK(run_of({"-c"}).resume == "last");
    CHECK(run_of({"-r"}).resume == "pick");
    CHECK(run_of({"-r", "2"}).resume == "2");

    const auto resumed = run_of({"-r", "add", "tests"});
    CHECK(resumed.resume == "pick");
    CHECK(resumed.prompt == "add tests");
}
