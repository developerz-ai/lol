#include "lol/cli.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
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

TEST_CASE("cli: a subcommand with an extra argument is a usage error", "[cli]") {
    using lol::cli::parse;
    for (const auto& args : {Args{"init", "now"},
                             Args{"models", "work", "home"},
                             Args{"update", "--nope"},
                             Args{"update", "--pre", "x"}}) {
        INFO(args.front() << " " << args[1]);
        const auto parsed = parse(args);
        REQUIRE_FALSE(parsed.has_value());
        // The error ends on the subcommand's usage line, which main prints before exit 2.
        CHECK(parsed.error().message.find("\nusage: lol " + std::string{args.front()}) !=
              std::string::npos);
    }
}

TEST_CASE("cli: -h after a subcommand is that subcommand's help", "[cli]") {
    using namespace lol::cli;
    for (const auto* sub : {"init", "models", "update", "bug"}) {
        INFO(sub);
        for (const auto* flag : {"-h", "--help"}) {
            const auto parsed = parse(Args{sub, flag});
            REQUIRE(parsed.has_value());
            REQUIRE(std::holds_alternative<Help>(*parsed));
            const auto& topic = std::get<Help>(*parsed).topic;
            CHECK(topic == sub);
            CHECK(help_text(topic).starts_with(std::string{"usage: lol "} + sub));
        }
    }
    // Anywhere among the subcommand's arguments, as most CLIs take it.
    CHECK(std::get<Help>(*parse(Args{"update", "--pre", "-h"})).topic == "update");
    CHECK(std::get<Help>(*parse(Args{"models", "work", "--help"})).topic == "models");
    // `lol bug` takes flags as words: only a lone -h is help.
    CHECK(std::get<Bug>(*parse(Args{"bug", "-h", "crashes"})).text == "-h crashes");
    CHECK(std::get<Help>(*parse(Args{"-h"})).topic.empty());
    CHECK(help_text("") == help_text("nope"));
    CHECK(help_text("models") != help_text(""));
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
    CHECK_FALSE(std::get<Update>(*parse(Args{"update"})).pre);
    CHECK_FALSE(parse(Args{"update", "--nope"}).has_value());
    CHECK_FALSE(parse(Args{"update", "--pre", "x"}).has_value());
    const auto pre = parse(Args{"update", "--pre"});
    REQUIRE(pre.has_value());
    REQUIRE(std::holds_alternative<Update>(*pre));
    CHECK(std::get<Update>(*pre).pre);

    CHECK(std::get<Bug>(*parse(Args{"bug"})).text.empty());
    CHECK(std::get<Bug>(*parse(Args{"bug", "-p", "hangs on exit"})).text == "-p hangs on exit");
    CHECK(std::holds_alternative<Help>(*parse(Args{"bug", "--help"})));
    CHECK(run_of(Args{"bug in the parser"}).prompt == "bug in the parser");

    const auto models = parse(Args{"models", "work"});
    REQUIRE(models.has_value());
    REQUIRE(std::holds_alternative<Models>(*models));
    CHECK(std::get<Models>(*models).profile == "work");
    // A profile's name may start with a dash, as a TOML table `[-work.api]` may.
    CHECK(std::get<Models>(*parse(Args{"models", "-work"})).profile == "-work");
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

TEST_CASE("cli: caps are off unless passed, and must be positive numbers", "[cli]") {
    using lol::cli::parse;
    const auto plain = run_of({"-p", "go"});
    CHECK_FALSE(plain.max_cost_usd.has_value());
    CHECK_FALSE(plain.max_turns.has_value());
    CHECK_FALSE(plain.width.has_value());

    for (const auto* bad : {"0", "-1", "abc", "2x", "", "nan", "inf"}) {
        INFO(bad);
        CHECK_FALSE(parse(Args{"--max-cost", bad}).has_value());
    }
    CHECK_FALSE(parse(Args{"--max-turns", "1.5"}).has_value());
    // Above INT_MAX would narrow to 0, the same as no cap: refused at parse time.
    CHECK_FALSE(parse(Args{"--max-turns", "4294967296"}).has_value());
    CHECK_FALSE(parse(Args{"--width", "2147483648"}).has_value());
    CHECK(run_of({"-p", "--max-turns", "2147483647", "go"}).max_turns == 2147483647);
    CHECK_FALSE(parse(Args{"--width", "0"}).has_value());
    CHECK_FALSE(parse(Args{"--width"}).has_value());

    const auto capped =
        run_of({"-p", "--max-cost", "2.5", "--max-turns", "40", "--width", "3", "go"});
    CHECK(capped.max_cost_usd == 2.5);
    CHECK(capped.max_turns == 40);
    CHECK(capped.width == 3);
    CHECK(capped.prompt == "go");
}

TEST_CASE("cli: help lists every flag the parser takes", "[cli]") {
    const auto help = lol::cli::help_text();
    for (const auto* flag : {"-p",
                             "-c",
                             "-r",
                             "-m",
                             "-w",
                             "--json",
                             "--max-cost",
                             "--max-turns",
                             "--width",
                             "init",
                             "models",
                             "update",
                             "--pre",
                             "-v"}) {
        INFO(flag);
        CHECK(help.find(flag) != std::string_view::npos);
    }
    CHECK(help.find("4 needs input") != std::string_view::npos); // decision 017
}
