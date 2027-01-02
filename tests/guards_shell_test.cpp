// How a shell line is read (guards/shell.hpp), for each way to quote that bash has. What the reader
// takes for text hides from every guard, and from the report. tests/shell_oracle_test.cpp holds it
// against bash itself.
#include "lol/app/tool_facts.hpp"
#include "lol/guards/guards.hpp"
#include "lol/guards/shell.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::guards;

namespace {

using Lines = std::vector<Words>;

} // namespace

TEST_CASE("guards: what follows `$'…'` is read", "[guards]") {
    for (const std::string_view before : {R"(echo $'don\'t')",
                                          R"(printf $'it\'s\n' >> notes.md)",
                                          R"(echo a$'\'')",
                                          R"~(echo "$(echo $'it\'s)')")~",
                                          R"~(x=$(echo $'\')'))~",
                                          R"(echo $"it's")"}) {
        CAPTURE(before);
        const auto line = std::format("{}; git stash", before);
        CHECK_FALSE(allowed(inspect_command(line, {.repo_root = "/r", .cwd = "/r"})));
        // No key gets into a commit unseen.
        CHECK(git_stops(std::format("{}\ngit add -A && git commit -m x", before)).programs ==
              std::vector<std::string>{"git"});
        CHECK(lol::app::final_commands(
                  {.name = "bash", .args = {{"command", std::format("{}; rm a", before)}}}) ==
              std::vector<std::string>{"rm a"});
    }
}

TEST_CASE("guards: `$'…'` is the text that bash makes of it", "[guards]") {
    CHECK(simple_commands(R"(a $'it\'s' $'a\tb\n' $'\x41\101\e[0m' x$'y'z $'\q' $"a b")") ==
          Lines{{"a", "it's", "a\tb\n", "AA\x1b[0m", "xyz", "\\q", "a b"}});
    CHECK(simple_commands(R"(a "$'b'" '$'c)") ==
          Lines{{"a", "$'b'", "$c"}}); // it is none in quotes
    CHECK(simple_commands("cat <<$'EOF'\nit's\nEOF\nb") == Lines{{"cat"}, {"b"}});
}

TEST_CASE("guards: arithmetic opens no here-document", "[guards]") {
    for (const std::string_view before : {"((x = 1 << 3))",
                                          "if (( a << 2 )); then b; fi",
                                          "for ((i = 1; i < 64; i <<= 1)); do b; done",
                                          "while ((x<<=1)); do b; done",
                                          "! (( 1 << 2 ))"}) {
        CAPTURE(before);
        CHECK_FALSE(allowed(inspect_command(std::format("{}\ngit stash", before),
                                            {.repo_root = "/r", .cwd = "/r"})));
    }
    // Two shells, one in the other, are none.
    CHECK(simple_commands("((cd a; ls) | wc)") == Lines{{"cd", "a"}, {"ls"}, {"wc"}});
}
