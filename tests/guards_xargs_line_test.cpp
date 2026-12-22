#include "lol/guards/xargs_line.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace {

using lol::guards::XargsLine;
using Words = std::vector<std::string>;

} // namespace

TEST_CASE("xargs line: the program stands past the options and their values", "[guards]") {
    CHECK(XargsLine({"rm", "-f"}).program == 0);
    CHECK(XargsLine({"-r", "-n", "10", "-P4", "rm"}).program == 4);
    CHECK(XargsLine({"-0n", "1", "--max-procs", "4", "--max-args=2", "--", "rm"}).program == 6);
    CHECK(XargsLine({"-I", "%", "rm", "%"}).marker == "%");
    CHECK(XargsLine({"-I{}", "rm", "{}"}).program == 1);
    CHECK(XargsLine({"-n"}).program == 1);
}

TEST_CASE("xargs line: how it cuts what it reads", "[guards]") {
    CHECK(XargsLine({"rm"}).words_of("./a b.py") == Words{"./a", "b.py"});
    CHECK(XargsLine({"rm"}).words_of("a 'b c' d\\ e \"f\"g") == Words{"a", "b c", "d e", "fg"});
    // A zero in a number is no `-0`.
    for (const auto* counts : {"-n10", "-P10", "-L10", "--max-args=10"}) {
        CAPTURE(counts);
        CHECK(XargsLine({counts, "rm"}).words_of("a b") == Words{"a", "b"});
    }
    CHECK(XargsLine({"-0", "rm"}).cuts.empty());
    CHECK(XargsLine({"-r0", "rm"}).cuts.empty());
    CHECK(XargsLine({"--null", "rm"}).cuts.empty());
    CHECK(XargsLine({"-I{}", "rm", "{}"}).words_of("a b\nc 'd'") == Words{"a b", "c d"});
    CHECK(XargsLine({"-d", "\\n", "rm"}).words_of("a b\nc 'd'") == Words{"a b", "c 'd'"});
    CHECK(XargsLine({"-d", "\\n", "rm"}).known);
    for (const auto& other : {Words{"-d", ",", "rm"},
                              Words{"-a", "list", "rm"},
                              Words{"--arg-file=list", "rm"},
                              Words{"--delim=x", "rm"}}) {
        CAPTURE(other);
        CHECK_FALSE(XargsLine(other).known);
    }
}

TEST_CASE("xargs line: a filter that only drops or orders lines", "[guards]") {
    const auto passes = [](const Words& words) { return lol::guards::passes_lines(words, 0); };
    for (const auto& same : {Words{"grep", "-v", "keep"},
                             Words{"grep", "-ve", "keep", "-e", "x"},
                             Words{"sort", "-u"},
                             Words{"head", "-n", "3"},
                             Words{"tail", "-3"},
                             Words{"uniq"}}) {
        CAPTURE(same);
        CHECK(passes(same));
    }
    for (const auto& other : {Words{"grep", "-o", "x"},
                              Words{"grep", "x", "list.txt"},
                              Words{"grep", "-e", "x", "list.txt"},
                              Words{"grep", "--count", "x"},
                              Words{"sort", "list.txt"},
                              Words{"head", "-c", "3"},
                              Words{"uniq", "-c"},
                              Words{"sed", "s/a/b/"}}) {
        CAPTURE(other);
        CHECK_FALSE(passes(other));
    }
}
