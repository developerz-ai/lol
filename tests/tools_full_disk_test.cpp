// `write` and `edit` on a disk that is full: the user's file is what it was, no half of a new one
// lies beside it, and the model hears of it. A check of an error left out of tools/fs.cpp would put
// a file cut short in place of the whole one, and nothing else would be red.

#include "lol/tools/builtin.hpp"
#include "lol/tools/fs.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include <sys/resource.h>

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <set>
#include <string>
#include <string_view>

using lol::test::ToolHarness;
namespace fs = std::filesystem;
namespace json = boost::json;

namespace {

constexpr std::string_view kSeventh = "line 7 of a file that is whole\n";

// Whole lines, `bytes` of them or a little more.
std::string body(std::size_t bytes) {
    std::string out;
    for (int i = 0; out.size() < bytes; ++i) {
        out += std::format("line {} of a file that is whole\n", i);
    }
    return out;
}

// While it lives no file can grow past `room` bytes: what a disk filling up looks like.
class FullDisk {
public:
    explicit FullDisk(rlim_t room) : quiet_(SIGXFSZ, SIG_IGN), full_(RLIMIT_FSIZE, room) {
        REQUIRE((quiet_.ok() && full_.ok()));
    }

private:
    lol::test::ScopedSignal quiet_;
    lol::test::ScopedRlimit full_;
};

lol::tools::ToolResult
on_full_disk(ToolHarness& h, const lol::tools::Tool& tool, const json::object& args, rlim_t room) {
    const FullDisk full(room);
    return h.call(tool, args);
}

// The user's directory, without lol's own scratch in tmp/.
std::set<std::string> names_in(const lol::test::TempDir& dir) {
    std::set<std::string> out;
    for (const auto& e : fs::directory_iterator(dir.path())) {
        out.insert(e.path().filename().string());
    }
    out.erase("tmp");
    return out;
}

} // namespace

TEST_CASE("write: a full disk leaves the old file whole, and makes no half of a new one",
          "[tools][write]") {
    ToolHarness h;
    const auto old = body(3'000);
    const auto p = put(h.dir, "a.txt", old);
    REQUIRE_FALSE(h.call(lol::tools::read_tool(), {{"path", p.string()}}).is_error);
    for (const auto* const name : {"a.txt", "new.txt"}) {
        const auto r = on_full_disk(h,
                                    lol::tools::write_tool(),
                                    {{"path", (h.dir / name).string()}, {"content", body(900'000)}},
                                    64UZ * 1024);
        INFO(name << ": " << r.content);
        CHECK(r.is_error);
        CHECK(slurp(h.dir, "a.txt") == old);
        CHECK(names_in(h.dir) == std::set<std::string>{"a.txt"});
    }
}

TEST_CASE("edit: a full disk leaves the old file whole, whatever its size", "[tools][edit]") {
    ToolHarness h;
    // One write, several, and a file that is edited through its mapping.
    for (const std::size_t size : {3'000UZ, 300'000UZ, 6'500'000UZ}) {
        const auto old = body(size);
        const auto p = put(h.dir, "a.txt", old);
        static_cast<void>(h.call(lol::tools::read_tool(), {{"path", p.string()}}));
        const auto r =
            on_full_disk(h,
                         lol::tools::edit_tool(),
                         {{"path", p.string()},
                          {"edits",
                           json::array{json::object{{"old", kSeventh},
                                                    {"new", std::format("7\n{}", kSeventh)}}}}},
                         size / 2);
        INFO(size << ": " << r.content.substr(0, 400));
        CHECK(r.is_error);
        CHECK(slurp(h.dir, "a.txt") == old);
        CHECK(names_in(h.dir) == std::set<std::string>{"a.txt"});
    }
}

TEST_CASE("edit: where one of several files finds no room, none is changed", "[tools][edit]") {
    ToolHarness h;
    const auto small = body(3'000);
    const auto large = body(300'000);
    static_cast<void>(put(h.dir, "a.txt", small));
    static_cast<void>(put(h.dir, "b.txt", large));
    const json::object each{{"old", "whole"}, {"new", "in parts"}, {"all", true}};
    const auto r = on_full_disk(
        h, lol::tools::edit_tool(), {{"paths", "*.txt"}, {"edits", json::array{each}}}, 100'000);
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == small);
    CHECK(slurp(h.dir, "b.txt") == large);
    CHECK(names_in(h.dir) == std::set<std::string>{"a.txt", "b.txt"});
}

// How lol writes its own files: config.toml with the keys in it, a server's cookies, a session's
// copy.
TEST_CASE("write_atomic: a full disk leaves the file there was", "[tools][write]") {
    const lol::test::TempDir dir;
    const auto p = put(dir, "config.toml", "the keys\n");
    for (const bool secret : {false, true}) {
        const auto wrote = [&] {
            const FullDisk full(1024);
            return secret ? lol::tools::write_private(p, body(3'000))
                          : lol::tools::write_atomic(p, body(3'000));
        }();
        CHECK_FALSE(wrote.has_value());
        CHECK(slurp(dir, "config.toml") == "the keys\n");
        CHECK(names_in(dir) == std::set<std::string>{"config.toml"});
    }
}
