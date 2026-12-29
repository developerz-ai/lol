#include "lol/agent/command_log.hpp"
#include "lol/agent/evidence.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <format>
#include <string>

namespace {

using namespace lol::agent;

} // namespace

TEST_CASE("bash exit codes come only from the bash result head", "[agent][judge]") {
    CHECK(bash_exit_code("exit=0 (812 ms)\nok") == 0);
    CHECK(bash_exit_code("exit=2 (1 ms)") == 2);
    CHECK_FALSE(bash_exit_code("task_id=7 running"));
    CHECK_FALSE(bash_exit_code("exit=x"));
    CHECK_FALSE(bash_exit_code("tests pass, exit=0"));
}

TEST_CASE("evidence: the proof stays listed however much was read after it", "[agent][judge]") {
    CommandLog log;
    log.record({.agent = "main", .command = "bin/check", .output = "all green"});
    for (int i = 0; i < 100; ++i) {
        log.record({.agent = "explore", .command = std::format("f{}", i), .tool = "read"});
    }
    const auto shown = log.shown(kEvidenceCommands);
    REQUIRE(shown.size() == kEvidenceCommands);
    CHECK(shown.front().command == "bin/check");
    CHECK(shown.front().output == "all green");
    CHECK(shown.back().command == "f99");
}

TEST_CASE("evidence: after many commands, what this request read is listed and a new fact",
          "[agent][judge]") {
    const auto commands = [](CommandLog& log, int n) {
        for (int i = 0; i < n; ++i) {
            log.record({.agent = "main", .command = std::format("c{}", i)});
        }
    };
    CommandLog log;
    commands(log, 90);
    const bool same_request = GENERATE(false, true);
    if (!same_request) {
        log.begin_request();
    }
    const auto before = log.facts();
    log.record({.agent = "main", .command = "calc.py", .tool = "read", .output = "def clamp"});
    CHECK(log.facts() != before);
    const auto shown = log.shown(kEvidenceCommands);
    REQUIRE(shown.size() == kEvidenceCommands);
    CHECK(shown.back().command == "calc.py");
    CHECK_FALSE(shown.back().earlier);
    const auto now = log.facts();
    log.record({.agent = "main", .command = "calc.py", .tool = "read", .output = "def clamp"});
    CHECK(log.facts() == now); // the same once more is none
}

TEST_CASE("command log: a ring of the newest 400, counted in full", "[agent][judge]") {
    CommandLog log;
    for (int i = 0; i < 1000; ++i) {
        log.record(CommandRecord{"main", std::format("cmd {}", i), 0});
    }
    CHECK(log.size() == 1000);
    const auto last = log.last(1000);
    REQUIRE(last.size() == CommandLog::kRecordsKept);
    CHECK(last.front().seq == 601);
    CHECK(last.back().seq == 1000);
    CHECK(log.prove("item", 5) == CommandLog::Proved::not_kept);
    CHECK(log.prove("item", 999) == CommandLog::Proved::first);
    CHECK(log.prove("item", 1000) == CommandLog::Proved::again);
    log.begin_request();
    log.record(CommandRecord{"main", "after", 0});
    const auto shown = log.shown(80);
    CHECK(std::ranges::count_if(shown, [](const auto& c) { return !c.earlier; }) == 1);
    log.keep_proofs_of({"other"});
    CHECK(log.proofs().empty());
}
