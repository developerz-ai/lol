#include "lol/app/ended_call.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>

using namespace lol::app;

namespace {

std::optional<LoneCommand> alone(const std::string& line) {
    return lone_command({.line = line, .result = "exit=0 (40 ms)\n"});
}

} // namespace

TEST_CASE("ended call: a line that only redirects runs no command", "[app]") {
    for (const std::string line : {"> out.txt",
                                   "2> err.log",
                                   ">> a > b",
                                   "time > out.txt",
                                   "A=1 > out.txt",
                                   "cd src && > out.txt"}) {
        INFO(line);
        CHECK_FALSE(alone(line));
    }

    SECTION("nor does it hide the one beside it") {
        for (const std::string line : {"> out.txt; make test", "make test > out.txt; > err.log"}) {
            INFO(line);
            const auto command = alone(line).value_or(LoneCommand{});
            CHECK(command.program == "make");
            CHECK(command.name == "make test");
        }
    }
}
