#include "lol/cli.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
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

TEST_CASE("cli: init takes one url", "[cli]") {
    using lol::cli::parse;
    const auto url = [](const Args& args) {
        const auto parsed = parse(args);
        REQUIRE(parsed.has_value());
        REQUIRE(std::holds_alternative<lol::cli::Init>(*parsed));
        return std::get<lol::cli::Init>(*parsed).url;
    };
    CHECK(url({"init"}).empty());
    CHECK(url({"init", "router.example.com"}) == "router.example.com");
    for (const auto& args : {Args{"init", "router.example.com", "work"}, Args{"init", "--yes"}}) {
        const auto parsed = parse(args);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message == "init takes one URL, no flags\nusage: lol init [url]");
    }
}

TEST_CASE("cli: connect takes a url and a profile, and leaves a prompt alone", "[cli]") {
    using lol::cli::Init;
    using lol::cli::parse;
    const auto connect = [](const Args& args) {
        const auto parsed = parse(args);
        REQUIRE(parsed.has_value());
        REQUIRE(std::holds_alternative<Init>(*parsed));
        CHECK(std::get<Init>(*parsed).connect);
        return std::get<Init>(*parsed);
    };
    const auto both = connect({"connect", "https://router-ai.example.com/", "work"});
    CHECK(both.url == "https://router-ai.example.com/");
    CHECK(both.profile == "work");
    CHECK(connect({"connect", "router.example.com"}).profile.empty());
    CHECK(connect({"connect", "localhost:8080", "home"}).profile == "home");
    CHECK(connect({"connect", "router"}).url == "router"); // no address: said there, no paid run
    CHECK_FALSE(std::get<Init>(*parse(Args{"init", "router.example.com"})).connect);
    for (const auto& args : {Args{"connect"},
                             Args{"connect", "--yes"},
                             Args{"connect", "router.example.com", "a", "b"}}) {
        const auto parsed = parse(args);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.ends_with("\nusage: lol connect <url> [profile]"));
        CHECK(parsed.error().message.contains("lol -- connect")); // "connect main.cpp to the build"
    }
    CHECK(run_of({"connect", "the", "form", "to", "the", "API"}).prompt ==
          "connect the form to the API");
    CHECK(run_of({"connect", "stripe", "payments"}).prompt == "connect stripe payments");
}

TEST_CASE("cli: a mistyped flag names the one that was meant", "[cli]") {
    const auto why = [](const Args& args) {
        const auto parsed = lol::cli::parse(args);
        REQUIRE_FALSE(parsed.has_value());
        return parsed.error().message;
    };
    CHECK(why({"--modle", "opus", "-p", "hi"}) ==
          "unknown flag --modle: did you mean --model? (lol -h)");
    CHECK(why({"--jsno", "-p", "hi"}).contains("did you mean --json?"));
    CHECK(why({"--max_cost=5", "-p", "hi"}).contains("--max_cost: did you mean --max-cost?"));
    CHECK(why({"--verison"}).contains("did you mean --version?"));
    CHECK(why({"--updaet"}).contains("did you mean lol update?")); // a subcommand takes no dashes
    CHECK(why({"--init"}).contains("did you mean lol init?"));
    CHECK(why({"-pc"}) == "unknown flag -pc: did you mean -p -c? (lol -h)");
    // Nothing near: no guess.
    for (const auto* flag : {"--yes", "--verbose", "--nope", "-x", "-px", "--pre"}) {
        CHECK(why({flag, "-p", "hi"}) == std::string{"unknown flag "} + flag + " (lol -h)");
    }
}

TEST_CASE("cli: a lone word that is a mistyped command is no prompt", "[cli]") {
    using lol::cli::parse;
    // Sent to a model, `lol modles` would be a paid run on the goal "modles".
    for (const auto& [word, command] : {std::pair{"modles", "lol models"},
                                        std::pair{"model", "lol models"},
                                        std::pair{"used", "lol use"},
                                        std::pair{"udpate", "lol update"},
                                        std::pair{"upgrade", "lol update"},
                                        std::pair{"inti", "lol init"},
                                        std::pair{"login", "lol connect <url>"},
                                        std::pair{"help", "lol -h"},
                                        std::pair{"version", "lol -v"},
                                        std::pair{"resume", "lol -r"},
                                        std::pair{"continue", "lol -c"}}) {
        INFO(word);
        const auto parsed = parse(Args{word});
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message == std::string{"no command "} + word + ": did you mean " +
                                            command + "?\nfix: " + command +
                                            ", or, when it is your prompt: lol -- " + word);
        CHECK(run_of({"--", word}).prompt == word); // the way it says
        CHECK(run_of({"-p", word}).prompt == word); // a script's prompt is never guessed at
        CHECK(run_of({word, "the", "parser"}).prompt == std::string{word} + " the parser");
    }
    // Beside a flag too, where a subcommand's own name is none: it has to come first.
    for (const auto& args : {Args{"-m", "small", "models"},
                             Args{"models", "-m", "small"},
                             Args{"-w", "wt1", "modles"},
                             Args{"--max-cost", "5", "help"}}) {
        INFO(args.front() << " " << args[1]);
        const bool first = args.front() == "models"; // a subcommand's usage error, as it was
        const auto parsed = parse(args);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains(
            first ? "usage: lol models" : "beside a flag is no command: did you mean "));
    }
    CHECK(parse(Args{"-m", "small", "models"}).error().message ==
          "models beside a flag is no command: did you mean lol models?\n"
          "fix: lol models, or, when it is your prompt, -- before it: -- models");
    CHECK(run_of({"-m", "small", "--", "models"}).prompt == "models");
    CHECK(run_of({"-m", "small", "-p", "models"}).prompt == "models");
    CHECK(run_of({"-m", "small", "refactor"}).prompt == "refactor");
    CHECK(run_of({"-m", "small", "models", "are", "slow"}).prompt == "models are slow");
    CHECK(run_of({"-c", "continue"}).prompt == "continue"); // to the session: an answer
    // A command of the REPL and a `!` line are what they say, however near.
    for (const auto* prompt : {"/init",
                               "/resume",
                               "/bug",
                               "!init",
                               "init.",
                               "@model",
                               "test",
                               "refactor",
                               "hello",
                               "fix the tests",
                               "models are slow"}) {
        CHECK(run_of({prompt}).prompt == prompt);
    }
}

TEST_CASE("cli: a subcommand with an extra argument is a usage error", "[cli]") {
    using lol::cli::parse;
    for (const auto& args : {Args{"init", "now", "then"},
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

TEST_CASE("cli: a flag a subcommand does not have is named as one, not as a profile", "[cli]") {
    for (const auto* sub : {"models", "use"}) {
        const auto parsed = lol::cli::parse(Args{sub, "--json"});
        REQUIRE_FALSE(parsed.has_value());
        CHECK(
            parsed.error().message.starts_with(std::string{sub} + " has no flag --json\nusage: "));
        CHECK_FALSE(parsed.error().json); // it prints no events
    }
}

TEST_CASE("cli: a usage error says when it is a --json run's", "[cli]") {
    const auto json = [](const Args& args) {
        const auto parsed = lol::cli::parse(args);
        REQUIRE_FALSE(parsed.has_value());
        return parsed.error().json;
    };
    CHECK(json({"-p", "--json", "--nope", "hi"}));
    CHECK(json({"-p", "--max-cost", "0", "hi", "--json"}));
    CHECK(json({"--json", "hi"}));
    CHECK_FALSE(json({"-p", "--nope", "hi"}));
    CHECK_FALSE(json({"-p", "--nope", "--", "--json"}));
}

TEST_CASE("cli: -h after a subcommand is that subcommand's help", "[cli]") {
    using namespace lol::cli;
    for (const auto* sub : {"connect", "init", "models", "use", "update", "bug"}) {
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

TEST_CASE("cli: use takes one profile; with more words it is the prompt it was in 1.4", "[cli]") {
    using namespace lol::cli;
    CHECK(run_of({"use", "tabs", "in", "the", "Makefile"}).prompt == "use tabs in the Makefile");
    CHECK(run_of({"use", "tabs", "-p"}).headless);
    CHECK(run_of({"--", "use", "tabs"}).prompt == "use tabs");
    CHECK(std::get<Use>(*parse(Args{"use"})).profile.empty());
    CHECK(std::get<Use>(*parse(Args{"use", "work"})).profile == "work");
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
    for (const auto* flag :
         {"lol -p ",        "lol -c ",      "lol -r ",       "lol -m ",        "lol -w ",
          " --json ",       " --max-cost ", " --max-turns ", " --width ",      "[--pre]",
          "lol -v ",        "lol -h ",      " | --version ", " | --help ",     " | --print ",
          " | --continue ", " | --resume ", " | --model ",   " | --worktree ", " -- <prompt"}) {
        INFO(flag);
        CHECK(help.find(flag) != std::string_view::npos);
    }
    for (const auto* command :
         {"lol connect <url>", "init", "models", "lol use [profile]", "update"}) {
        INFO(command);
        CHECK(help.find(command) != std::string_view::npos);
    }
    CHECK(help.find("4 needs input") != std::string_view::npos); // decision 017
}

TEST_CASE("cli: help starts with what a first run needs and fits a terminal", "[cli]") {
    const auto help = lol::cli::help_text();
    const auto first = help.substr(0, help.find("lol -p"));
    for (const auto* needed : {"lol init", "ANTHROPIC_API_KEY", "OPENROUTER_API_KEY"}) {
        INFO(needed);
        CHECK(first.contains(needed));
    }
    for (const auto line : std::views::split(help, '\n')) {
        const std::string_view text{line};
        INFO(text);
        // Columns, not bytes: the continuation bytes of an em dash take none.
        CHECK(std::ranges::count_if(text, [](char c) {
                  return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U;
              }) <= 80);
    }
}

TEST_CASE("cli: a flag's value that is empty or another flag is an error", "[cli]") {
    using lol::cli::parse;
    // `lol -m $EMPTY -p fix`: the shell drops the empty word, -m would take -p.
    for (const auto& args : {Args{"-m", "-p", "fix"},
                             Args{"-m", "", "-p", "fix"},
                             Args{"-w", "--json"},
                             Args{"--model=", "-p", "x"},
                             Args{"--max-turns", "-p"}}) {
        const auto parsed = parse(args);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("needs a value"));
    }
}

TEST_CASE("cli: --flag=value works for every flag that takes one", "[cli]") {
    const auto run =
        run_of({"--model=kimi", "--worktree=wt1", "--max-cost=2.5", "--max-turns=4", "-p", "go"});
    CHECK(run.model == "kimi");
    CHECK(run.worktree == "wt1");
    CHECK(run.max_cost_usd == 2.5);
    CHECK(run.max_turns == 4);
    CHECK(run_of({"--resume=2"}).resume == "2");
    CHECK_FALSE(lol::cli::parse(Args{"--json=1", "-p"}).has_value()); // takes no value
}

TEST_CASE("cli: a number after -r is always an index, never a paid prompt", "[cli]") {
    using lol::cli::parse;
    CHECK(run_of({"-r", "5"}).resume == "5"); // past the 4th kept: the session layer checks
    CHECK(run_of({"-r", "5"}).prompt.empty());
    CHECK(run_of({"-r", "12", "go", "on"}).prompt == "go on");
    for (const auto* bad : {"0", "007x"}) {
        INFO(bad);
        const auto parsed = parse(Args{"-r", bad});
        if (std::string_view{bad} == "0") {
            REQUIRE_FALSE(parsed.has_value());
        } else {
            CHECK(std::get<lol::cli::Run>(*parsed).prompt == bad); // a word, not a number
        }
    }
}

TEST_CASE("cli: a session by its own number", "[cli]") {
    using lol::cli::parse;
    CHECK(run_of({"--resume=id:83"}).resume == "id:83");
    CHECK(run_of({"-r", "id:83"}).resume == "pick"); // a word after -r is the prompt, as ever
    CHECK(run_of({"-r", "id:83"}).prompt == "id:83");
    for (const auto* bad : {"--resume=id:", "--resume=id:0", "--resume=id:x", "--resume=id:8x"}) {
        INFO(bad);
        CHECK_FALSE(parse(Args{bad}).has_value());
    }
}

TEST_CASE("cli: a prompt that is not UTF-8 is made valid, and says so", "[cli]") {
    const auto run = run_of({"-p", "fix", "caf\xe9"});
    CHECK(run.prompt == "fix caf\xEF\xBF\xBD");
    CHECK(run.notice.contains("UTF-8"));
    CHECK(run_of({"-p", "café"}).notice.empty());
    const auto bug = lol::cli::parse(Args{"bug", "\xff"});
    REQUIRE(bug.has_value());
    CHECK(std::get<lol::cli::Bug>(*bug).text == "\xEF\xBF\xBD");
}

TEST_CASE("cli: the command that goes on with a run keeps its caps, and parses", "[cli]") {
    using lol::cli::next_command;
    lol::cli::Run run;
    run.prompt = "add auth";
    run.headless = true;
    CHECK(next_command(run, false, 83) == "lol -p --resume=id:83");
    CHECK(next_command(run, true, 83) == "lol -p --resume=id:83 -- '<answers>'");
    CHECK(next_command(run, true, 0).empty()); // never saved: any other command is another run's
    run.json = true;
    run.worktree = "auth";
    run.max_cost_usd = 2.5;
    run.max_turns = 40;
    run.width = 3;
    CHECK(next_command(run, true, 83) ==
          "lol -p --resume=id:83 --json -w auth --max-cost 2.5 --max-turns 40 --width 3 "
          "-- '<answers>'");
    const auto parsed = lol::cli::parse(Args{"-p",
                                             "--resume=id:83",
                                             "--json",
                                             "-w",
                                             "auth",
                                             "--max-cost",
                                             "2.5",
                                             "--max-turns",
                                             "40",
                                             "--width",
                                             "3",
                                             "--",
                                             "- use SQLite"});
    REQUIRE(parsed.has_value());
    const auto& next = std::get<lol::cli::Run>(*parsed);
    CHECK(next.resume == "id:83");
    CHECK(next.prompt == "- use SQLite");
    CHECK(next.max_cost_usd == run.max_cost_usd);
}
