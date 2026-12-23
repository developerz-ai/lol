#include "lol/app/stopwatch.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;
using Rows = std::vector<std::string>;

namespace {

struct Watch {
    Stopwatch watch;

    void ran(const std::string& line, std::chrono::milliseconds took, int exit = 0) {
        end(line, took, exit, false);
    }

    void beside(const std::string& line, std::chrono::milliseconds took) {
        end(line, took, 0, true);
    }

private:
    void end(const std::string& line, std::chrono::milliseconds took, int exit, bool beside) {
        const auto result = std::format("exit={} ({} ms)\nout", exit, took.count());
        provider::ToolCall call{.id = "1", .name = "bash"};
        call.args["command"] = line;
        EndedCall ended{.line = line, .result = result, .beside = beside};
        ended.shown = [](const std::string& dir) { return dir == "/repo" ? "" : dir; };
        for (auto& check : check_facts(call, {.call_id = "1", .content = result})) {
            ended.checks.emplace_back(std::move(check), CheckList::Ran{});
        }
        watch.ended(ended);
    }
};

} // namespace

TEST_CASE("stopwatch: a difference that a busy machine can make is no row", "[app]") {
    Watch w;
    w.ran("python3 report.py", 30s);
    w.ran("python3 fast.py", 900ms); // twenty times faster, and nobody would notice
    w.watch.edited();
    w.ran("python3 report.py", 4s); // one run on each side, less than ten times
    w.ran("python3 fast.py", 45ms);
    CHECK(w.watch.rows().empty());

    SECTION("two runs on each side say more than one") {
        Watch twice;
        twice.ran("python3 report.py", 30s);
        twice.ran("python3 report.py", 28s);
        twice.watch.edited();
        twice.ran("python3 report.py", 4s);
        CHECK(twice.watch.rows().empty());
        twice.ran("python3 report.py", 9s);
        CHECK(twice.watch.rows() == Rows{"python3 report.py 28 s → 9.0 s"});
    }
    SECTION("one run that is as slow as before takes it back") {
        Watch again;
        again.ran("python3 report.py", 34s);
        again.watch.edited();
        again.ran("python3 report.py", 200ms);
        CHECK(again.watch.rows().size() == 1);
        again.ran("python3 report.py", 31s);
        CHECK(again.watch.rows().empty());
    }
}

TEST_CASE("stopwatch: what else explains the time is no row", "[app]") {
    Watch w;
    SECTION("it was quicker before anybody changed a file: it keeps its result") {
        w.ran("python3 report.py", 34s);
        w.ran("python3 report.py", 200ms);
        w.watch.edited();
        w.ran("python3 report.py", 200ms);
    }
    SECTION("it failed") {
        w.ran("python3 report.py", 34s);
        w.watch.edited();
        w.ran("python3 report.py", 200ms, 1);
    }
    SECTION("its line hides how it ended") {
        w.ran("python3 report.py; true", 34s);
        w.watch.edited();
        w.ran("python3 report.py; true", 200ms);
    }
    SECTION("somebody else was at work") {
        w.beside("python3 report.py", 34s);
        w.watch.edited();
        w.ran("python3 report.py", 200ms);
    }
    SECTION("the line did more") {
        w.ran("python3 fetch.py && python3 report.py", 34s);
        w.watch.edited();
        w.ran("python3 report.py", 200ms);
    }
    SECTION("another command, by its arguments or its environment") {
        w.ran("N=100 python3 report.py", 34s);
        w.ran("python3 report.py --all", 34s);
        w.watch.edited();
        w.ran("N=1 python3 report.py", 200ms);
        w.ran("python3 report.py", 200ms);
    }
    SECTION("a script on the line itself, which has no name") {
        w.ran("python3 - <<'E'\nimport a\nE", 34s);
        w.watch.edited();
        w.ran("python3 - <<'E'\nimport b\nE", 200ms);
    }
    SECTION("its first time was after an edit: the run's own first try is nobody's before") {
        w.watch.edited();
        w.ran("python3 report.py", 34s);
        w.watch.edited();
        w.ran("python3 report.py", 200ms);
    }
    SECTION("a build and a test find their caches warm the second time") {
        w.ran("make test", 65s);
        w.watch.edited();
        w.ran("make test", 2s);
    }
    CHECK(w.watch.rows().empty());
}

TEST_CASE("stopwatch: a command that got clearly faster or slower over the edits", "[app]") {
    Watch w;
    w.ran("cd /repo && time python3 report.py > /tmp/before.txt", 34s);
    w.ran("python3 list.py", 1200ms);
    w.ran("make test", 65s);
    w.ran("make test", 61s);
    w.watch.edited();
    w.ran("cd /repo && python3 report.py > /tmp/after.txt && cmp /tmp/before.txt /tmp/after.txt",
          200ms);
    w.ran("python3 list.py", 15s);
    w.ran("make test 2>&1", 15s); // four times faster, seen once
    CHECK(w.watch.rows() == Rows{"python3 report.py 34 s → 0.2 s", "python3 list.py 1.2 s → 15 s"});
    w.ran("make test", 16s);
    CHECK(w.watch.rows().back() == "make test 61 s → 16 s");

    w.watch.edited(); // the code is not what was timed any more
    CHECK(w.watch.rows().front() == "python3 report.py 34 s → 0.2 s, before the last change");
    w.ran("cd /repo && python3 report.py", 300ms);
    CHECK(w.watch.rows().front() == "python3 report.py 34 s → 0.3 s");
}

TEST_CASE("ended call: the time is the command's own", "[app]") {
    CHECK(time_of("exit=0 (65012 ms)\nok") == 65012ms);
    CHECK(time_of("exit=143 (3 ms)") == 3ms);
    CHECK(time_of("still running after 600 s; moved to the background as bg_1 (pgid 7)") ==
          std::nullopt);
    CHECK(time_of("exit=0") == std::nullopt);
    CHECK(time_of("") == std::nullopt);
    CHECK(in_seconds(65012ms) == "65 s");
    CHECK(in_seconds(9960ms) == "10 s");
    CHECK(in_seconds(200ms) == "0.2 s");
}
