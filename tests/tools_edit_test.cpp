#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/charset.hpp"
#include "lol/tools/fs.hpp"

#include "support/platform.hpp"
#include "support/tools_fakes.hpp"
#include <sys/stat.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <format>
#include <fstream>
#include <string>

using lol::test::ToolHarness;
namespace json = boost::json;

namespace {

json::object one_edit(const std::filesystem::path& path,
                      std::string_view old,
                      std::string_view replacement,
                      bool all = false) {
    json::object e{{"old", old}, {"new", replacement}};
    if (all) {
        e["all"] = true;
    }
    return json::object{{"path", path.string()}, {"edits", json::array{e}}};
}

bool has(const std::string& s, std::string_view part) {
    return s.find(part) != std::string::npos;
}

boost::asio::awaitable<lol::tools::ToolResult> edit_on(lol::tools::Ctx ctx, json::object args) {
    co_return co_await lol::tools::edit_tool().run(args, ctx);
}

// Reads the file through the tool so the stale-read guard knows it.
void read_it(ToolHarness& h, const std::filesystem::path& p) {
    REQUIRE_FALSE(h.call(lol::tools::read_tool(), {{"path", p.string()}}).is_error);
}

} // namespace

TEST_CASE("edit: missing file says to use write", "[tools][edit]") {
    ToolHarness h;
    const auto r = h.call(lol::tools::edit_tool(), one_edit(h.dir / "nope.txt", "a", "b"));
    CHECK(r.is_error);
    CHECK(has(r.content, "use write"));
}

TEST_CASE("edit: refuses .git and lockfiles", "[tools][edit]") {
    ToolHarness h;
    const auto hook = put(h.dir, ".git/hooks/pre-commit", "exit 0\n");
    CHECK(has(h.call(lol::tools::edit_tool(), one_edit(hook, "0", "1")).content, ".git/"));
    const auto lock = put(h.dir, "Cargo.lock", "x\n");
    CHECK(has(h.call(lol::tools::edit_tool(), one_edit(lock, "x", "y")).content, "lockfile"));
    CHECK(slurp(h.dir, "Cargo.lock") == "x\n");
}

TEST_CASE("edit: miss returns the nearest numbered lines and changes nothing", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "alpha\nbeta\ngamma\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "beta\ngamma\ndelta", "x"));
    CHECK(r.is_error);
    CHECK(has(r.content, "2: beta"));
    CHECK(slurp(h.dir, "a.txt") == "alpha\nbeta\ngamma\n");
}

TEST_CASE("edit: already applied", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "new line\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "old line", "new line"));
    CHECK(r.is_error);
    CHECK(has(r.content, "already applied"));
}

TEST_CASE("edit: ambiguous old names the lines; all:true replaces every one", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x\ny\nx\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x", "z"));
    CHECK(r.is_error);
    CHECK(has(r.content, "lines 1, 3"));
    const auto all = h.call(lol::tools::edit_tool(), one_edit(p, "x", "z", true));
    CHECK_FALSE(all.is_error);
    CHECK(slurp(h.dir, "a.txt") == "z\ny\nz\n");
}

TEST_CASE("edit: an old that overlaps itself is ambiguous", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "banana\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "ana", "ANA"));
    CHECK(r.is_error);
    CHECK(has(r.content, "overlapping"));
    CHECK(slurp(h.dir, "a.txt") == "banana\n");
    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "ana", "ANA", true)).is_error);
    CHECK(slurp(h.dir, "a.txt") == "bANAna\n");
}

TEST_CASE("edit: many matches name ten lines, then a count", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", std::string(100000, 'x'));
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x", "y"));
    CHECK(r.is_error);
    CHECK(has(r.content,
              "old matches 100000 places (lines 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 and "
              "99990 more)"));
}

TEST_CASE("edit: a result of any size is streamed to disk, never built whole", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", std::string(4096, 'x'));
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x", std::string(4096, 'y'), true));
    CHECK_FALSE(r.is_error);
    CHECK(std::filesystem::file_size(p) == 4096UZ * 4096);
    CHECK(h.agent.files.check_fresh(p).has_value());
}

TEST_CASE("edit: a file over 5 MiB takes exact matches through the mapping", "[tools][edit]") {
    ToolHarness h;
    std::string text;
    for (int i = 0; i < 460'000; ++i) {
        text += "row " + std::to_string(i) + "\r\n";
    }
    REQUIRE(text.size() > lol::tools::kInMemoryEditBytes);
    const auto p = put(h.dir, "big.csv", text);
    // Never read: a unique exact match still edits; CRLF is kept.
    auto r = h.call(lol::tools::edit_tool(), one_edit(p, "row 150000\n", "ROW\nsplit\n"));
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content == "ok: 1 edits, +2 −1");
    auto now = slurp(h.dir, "big.csv");
    CHECK(has(now, "row 149999\r\nROW\r\nsplit\r\nrow 150001\r\n"));
    CHECK(now.size() == text.size()); // 12 bytes out, 12 in
    // Ambiguous: named by line.
    r = h.call(lol::tools::edit_tool(), one_edit(p, "row 19999", "x"));
    CHECK(r.is_error);
    // row 19999, then row 199990 (one line later since the edit above split a line in two)
    CHECK(has(r.content, "lines 20000, 199992"));
    // A miss shows where old comes closest, numbered, and why the ladder did not run.
    r = h.call(lol::tools::edit_tool(), one_edit(p, "row 76543\nrow 76544 typo\n", "x"));
    CHECK(r.is_error);
    CHECK(has(r.content,
              "old is not in the file; the closest place is line 76544:\n76539: row 76538\n"));
    CHECK(has(r.content, "\n76544: row 76543\n76545: row 76544\n"));
    CHECK(has(r.content, "\n76550: row 76549\nA file over"));
    CHECK(has(r.content, "takes exact matches only: copy old from those lines"));
    // all:true over every match, and the file is fresh for this agent after.
    r = h.call(lol::tools::edit_tool(), one_edit(p, "row ", "r", true));
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content == "ok: 459999 edits, +459999 −459999");
    CHECK(h.agent.files.check_fresh(p).has_value());
}

namespace {

// A key of three lines, as `read` never shows it, in a file of this size.
constexpr std::string_view kKeyLines = "alpha-1111-alpha\nbravo-2222-bravo\ncharlie-3333-charlie";

std::string with_key(std::size_t padding) {
    return std::format(
        "port = 1\nkey = \"{}\"\nhost = 2\n{}", kKeyLines, std::string(padding, '\n'));
}

constexpr std::size_t kOverMemory = lol::tools::kInMemoryEditBytes + 1;

} // namespace

TEST_CASE("edit: an old with a mark of the scrubber says so and shows no line of the key",
          "[tools][edit][slow]") {
    // Failure first: of marked lines alone it said to read the file again, which shows the mark
    // again; with others beside them it printed the lines of the key.
    const std::string mark(GENERATE(lol::config::kRedacted, lol::config::kHeaderNamed));
    const auto padding = GENERATE(0UZ, kOverMemory);
    const bool seen = GENERATE(true, false);
    CAPTURE(mark, padding, seen);
    ToolHarness h;
    const lol::config::Scrubber known{std::vector{std::string(kKeyLines)}};
    h.services.scrubber = [&known] { return &known; };
    const auto text = with_key(padding);
    const auto p = put(h.dir, "a.toml", text);
    if (seen) {
        read_it(h, p);
    }
    for (const auto& old : {mark,
                            mark + "\n" + mark,
                            std::format("port = 1\nkey = \"{0}\n{0}\n{0}\"\nhost = 2", mark),
                            std::format("3: {0}\n4: {0}\"\n5: host = 2", mark)}) {
        CAPTURE(old);
        auto args = one_edit(p, old, "x");
        // The call is refused as a whole, as for any miss.
        args.at("edits").as_array().push_back(
            json::object{{"old", "host = 2"}, {"new", "host = 3"}});
        const auto r = h.call(lol::tools::edit_tool(), args);
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(has(r.content,
                  "edit 1: old is not in the file. " + mark +
                      " in it may stand for a key that is: leave such lines out of old"));
        CHECK_FALSE(has(r.content, "read the file again"));
        CHECK_FALSE(has(r.content, "-1111-"));
        CHECK_FALSE(has(r.content, "-2222-"));
        CHECK_FALSE(has(r.content, "-3333-"));
        CHECK(slurp(h.dir, "a.toml") == text);
    }
    // The other lines can be changed, and what stands beside the key.
    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "host = 2", "host = 3")).is_error);
    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "key = \"", "token = \"")).is_error);
    CHECK(slurp(h.dir, "a.toml")
              .starts_with(std::format("port = 1\ntoken = \"{}\"\nhost = 3\n", kKeyLines)));
}

TEST_CASE("edit: a mark of the scrubber never takes the place of a key", "[tools][edit][slow]") {
    // Failure first: `KEY=.*` to the mark, over a glob, and every key in it was gone.
    const std::string mark(GENERATE(lol::config::kRedacted, lol::config::kHeaderNamed));
    const auto padding = GENERATE(0UZ, kOverMemory);
    CAPTURE(mark, padding);
    ToolHarness h;
    const lol::config::Scrubber known{std::vector<std::string>{"the-users-own"}};
    h.services.scrubber = [&known] { return &known; };
    const auto text = "PORT=1\nKEY=the-users-own\n" + std::string(padding, '\n');
    const auto p = put(h.dir, "a.env", text);
    const auto about = "KEY=x\nwhat lol writes: " + mark + "\n" + std::string(padding, '\n');
    put(h.dir, "about.env", about);
    const auto refused = [&](json::object args, std::string_view where) {
        for (const bool dry : {true, false}) {
            args["dry_run"] = dry;
            const auto r = h.call(lol::tools::edit_tool(), args);
            INFO(r.content);
            CHECK(r.is_error);
            CHECK(has(r.content, where));
            CHECK(has(r.content, mark + " in new stands for a key"));
            CHECK(slurp(h.dir, "a.env") == text);
            CHECK(slurp(h.dir, "about.env") == about); // all of the call or nothing
        }
    };
    for (const bool seen : {false, true}) {
        CAPTURE(seen);
        if (seen) {
            read_it(h, p);
        }
        refused(one_edit(p, "KEY=the-users-own", "KEY=" + mark), "edit 1: ");
    }
    const auto each = [&](std::string_view paths, std::string_view old, bool regex) {
        return json::object{
            {"paths", paths},
            {"edits",
             json::array{json::object{{"old", old}, {"new", "KEY=" + mark}, {"regex", regex}}}}};
    };
    refused(each("*.env", "KEY=the-users-own", false), "a.env: ");
    if (padding == 0) { // a regex reaches no bigger file
        refused(each("*.env", "KEY=.*", true), "a.env: ");
        auto one = each("", "KEY=.*", true);
        one.erase("paths");
        one["path"] = p.string();
        refused(one, "a.env: ");
    }
    // A file that has the mark already is about it, and one without a match is no reason.
    const auto meant = h.call(lol::tools::edit_tool(), each("*.env", "KEY=x", false));
    INFO(meant.content);
    CHECK_FALSE(meant.is_error);
    CHECK(slurp(h.dir, "about.env").starts_with("KEY=" + mark + "\n"));
    CHECK(slurp(h.dir, "a.env") == text);
    CHECK_FALSE(
        h.call(lol::tools::edit_tool(), one_edit(h.dir / "about.env", "what", mark)).is_error);
}

TEST_CASE("edit: the marks of the scrubber go into a file without a key", "[tools][edit][slow]") {
    // Failure first: the first `«redacted»` of a page about it was refused, whatever the tool.
    const std::string mark(GENERATE(lol::config::kRedacted, lol::config::kHeaderNamed));
    const auto padding = GENERATE(0UZ, kOverMemory);
    CAPTURE(mark, padding);
    ToolHarness h;
    const lol::config::Scrubber known{std::vector<std::string>{"the-users-own"}};
    h.services.scrubber = [&known] { return &known; };
    const auto text = "# Keys\nlol takes KEY=x out.\n" + std::string(padding, '\n');
    const auto p = put(h.dir, "a.md", text);
    read_it(h, p);
    // An `old` with the mark is only not there, and the file is no secret.
    const auto missed = h.call(lol::tools::edit_tool(),
                               one_edit(p, "lol takes KEY=x out.\nand " + mark, "nothing"));
    INFO(missed.content);
    CHECK(missed.is_error);
    CHECK_FALSE(has(missed.content, "stand for a key"));
    CHECK(has(missed.content, "2: lol takes KEY=x out."));

    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "KEY=x", "KEY=" + mark)).is_error);
    CHECK(slurp(h.dir, "a.md").starts_with("# Keys\nlol takes KEY=" + mark + " out.\n"));
    const auto all = [&](std::string_view old, bool regex) {
        put(h.dir, "a.md", text);
        const auto r =
            h.call(lol::tools::edit_tool(),
                   json::object{
                       {"paths", "*.md"},
                       {"edits",
                        json::array{json::object{{"old", old}, {"new", mark}, {"regex", regex}}}}});
        INFO(r.content);
        CHECK_FALSE(r.is_error);
        CHECK(slurp(h.dir, "a.md").starts_with("# Keys\nlol takes " + mark + " out.\n"));
    };
    all("KEY=x", false);
    if (padding == 0) {
        all("KEY=.", true);
    }
}

TEST_CASE("edit: a mark goes over no key that old takes in, whatever else old has",
          "[tools][edit]") {
    const std::string mark(lol::config::kRedacted);
    ToolHarness h;
    const lol::config::Scrubber known{std::vector<std::string>{"the-users-own"}};
    h.services.scrubber = [&known] { return &known; };
    const auto refused = [&](const std::string& text, const json::array& edits) {
        const auto p = put(h.dir, "a.env", text);
        read_it(h, p);
        for (const std::string by : {"path", "paths"}) {
            const auto r =
                h.call(lol::tools::edit_tool(),
                       json::object{{by, by == "path" ? p.string() : "*.env"}, {"edits", edits}});
            CAPTURE(by, r.content);
            CHECK(r.is_error);
            CHECK(has(r.content, "narrow the edit so that it leaves the key's line alone"));
            CHECK(slurp(h.dir, "a.env") == text);
        }
    };
    const auto one = [](std::string_view old, std::string_view with, bool regex = false) {
        return json::object{{"old", old}, {"new", with}, {"regex", regex}};
    };
    // Failure first: the mark that the file had was counted for the one that took the key's place.
    const auto both = std::format("A={}\nKEY=the-users-own\n", mark);
    refused(both, {one("A=[^z]*own", "KEY=" + mark, true)});
    refused(both, {one(both, std::format("KEY={}\n", mark))});
    // The place is counted in the file's own bytes, and line ends have two of them there.
    std::string dos;
    for (int i = 0; i < 100; ++i) {
        dos += "a line\r\n";
    }
    refused(dos + "KEY=the-users-own\r\nb\r\n", {one("KEY=the-users-own\nb", mark)});
    // And one edit's place may be far in front of the one before.
    const auto far = "KEY=the-users-own\n" + std::string(600UZ * 1024, '\n') + "END\n";
    refused(far, {one("END", mark), one("the-users-own", mark)});
}

TEST_CASE("edit: a mark goes beside a key, and over no part of one", "[tools][edit][slow]") {
    // Failure first: a key anywhere in the file kept the mark out of all of it, so no test about
    // the marks could be added to a file with a made-up key.
    constexpr std::size_t kMiB = 1024UZ * 1024;
    const std::string mark(lol::config::kRedacted);
    ToolHarness h;
    const lol::config::Scrubber known{std::vector<std::string>{"the-users-own"}};
    h.services.scrubber = [&known] { return &known; };
    // A big file is looked at in windows: over the end of one, and in the last one.
    const std::size_t size = GENERATE(1 * kMiB, 9 * kMiB);
    for (const std::size_t at : {30UZ, size / 2, 4 * kMiB - 6, 4 * kMiB, 8 * kMiB - 1, size - 13}) {
        if (at + 13 > size) {
            continue;
        }
        CAPTURE(size, at);
        std::string text = "about: x\n" + std::string(size - 9, '\n');
        text.replace(at, 13, "the-users-own");
        const auto p = put(h.dir, "a.log", text);
        const auto edit = [&](std::string_view old, std::string_view with, bool regex) {
            json::object one{{"old", old}, {"new", with}, {"regex", regex}};
            return h.call(
                lol::tools::edit_tool(),
                json::object{{"path", p.string()}, {"edits", json::array{std::move(one)}}});
        };
        for (const std::string_view part : {"the-users-own", "the-us", "rs-own", "users"}) {
            for (const bool regex : {false, true}) {
                if (regex && size > lol::tools::kInMemoryEditBytes) {
                    continue; // none works on a file of that size
                }
                CAPTURE(part, regex);
                const auto r = edit(part, mark, regex);
                CHECK(r.is_error);
                CHECK(has(r.content, mark + " in new stands for a key"));
                CHECK(slurp(h.dir, "a.log") == text);
            }
        }
        const auto beside = edit("about: x", "about: " + mark, false);
        INFO(beside.content);
        CHECK_FALSE(beside.is_error);
        CHECK(slurp(h.dir, "a.log") == text.replace(7, 1, mark));
        // One that was there may move with its line.
        CHECK_FALSE(edit("about: " + mark, "on: " + mark, false).is_error);
    }
}

TEST_CASE("edit: a mark goes over no key, whatever line ends it or the file has",
          "[tools][edit][slow]") {
    // Failure first: a key of `\n` was none in a file of `\r\n`, nor the other way round, so the
    // mark took its place.
    const std::string mark(lol::config::kRedacted);
    const auto dos = [](std::string_view text) {
        std::string out;
        for (const char c : text) {
            out += c == '\n' ? "\r\n" : std::string(1, c);
        }
        return out;
    };
    const std::string lines = "alpha-1111\nbravo-2222\ncharlie-3333";
    const bool dos_key = GENERATE(false, true);
    const bool dos_file = GENERATE(false, true);
    const std::size_t padding = GENERATE(0UZ, lol::tools::kInMemoryEditBytes);
    CAPTURE(dos_key, dos_file, padding);
    const lol::config::Scrubber known{std::vector{dos_key ? dos(lines) : lines}};
    ToolHarness h;
    h.services.scrubber = [&known] { return &known; };
    const auto lf = std::format("a = 1\nkey = {}\nb = 2\n", lines);
    const auto unix_text = lf + std::string(padding, '\n');
    const auto text = dos_file ? dos(unix_text) : unix_text;
    const auto p = put(h.dir, "a.txt", text);

    const auto edit = [&](const std::string& by, std::string_view old, bool regex) {
        const json::object one{{"old", old}, {"new", mark}, {"regex", regex}};
        return h.call(lol::tools::edit_tool(),
                      json::object{{by, by == "path" ? p.string() : std::string("*.txt")},
                                   {"edits", json::array{one}}});
    };
    read_it(h, p);
    for (const std::string by : {"path", "paths"}) {
        for (const auto& old : {std::string("bravo-2222"),
                                std::string("1111\nbravo-2222"),
                                "key = " + lines,
                                std::string("bravo-[0-9]+")}) {
            const bool regex = old.ends_with('+');
            if (padding > 0 && !old.starts_with("1111")) {
                continue; // no regex works on a file of that size; the others are as this one
            }
            const auto r = edit(by, old, regex);
            CAPTURE(old, by, r.content);
            CHECK(r.is_error);
            CHECK(has(r.content, mark + " in new stands for a key"));
        }
    }
    CHECK(slurp(h.dir, "a.txt") == text);
    CHECK_FALSE(edit("path", "a = 1", false).is_error); // beside it
    CHECK(slurp(h.dir, "a.txt") == mark + text.substr(5));
}

TEST_CASE("edit: looking for keys costs what the edit touches, not the file nor each place",
          "[tools][edit]") {
    // Failure first: a mark in `new` had every key of the file looked for and held, and the marks
    // of one replacement were counted again at each of its places.
    const std::string mark(lol::config::kRedacted);
    ToolHarness h;
    const lol::config::Scrubber known{std::vector<std::string>{"the-users-own"}};
    h.services.scrubber = [&known] { return &known; };
    const auto searched = [&](json::object args) {
        const auto before = lol::config::bytes_searched();
        const auto r = h.call(lol::tools::edit_tool(), std::move(args));
        INFO(r.content);
        CHECK_FALSE(r.is_error);
        return lol::config::bytes_searched() - before;
    };
    constexpr std::size_t kMiB = 1024UZ * 1024;
    std::string keys = "about: x\n" + std::string(64UZ * 1024, '\n');
    while (keys.size() < 2 * kMiB) {
        keys += "the-users-own\n";
    }
    for (const std::string by : {"path", "paths"}) {
        for (const std::size_t behind : {0UZ, 9 * kMiB}) { // and in a file that is mapped
            CAPTURE(by, behind);
            const auto p = put(h.dir, "a.log", keys + std::string(behind, '\n'));
            const json::object one{{"old", "about: x"}, {"new", "about: " + mark}};
            CHECK(searched(json::object{{by, by == "path" ? p.string() : std::string("*.log")},
                                        {"edits", json::array{one}}}) < kMiB);
        }
        // A long replacement at many places: its marks are counted once.
        const std::string long_one = mark + std::string(1024, '.');
        std::string places;
        for (int i = 0; i < 20'000; ++i) {
            places += "place\n";
        }
        for (const std::string old : {"place", "pl[a-z]ce"}) {
            const auto p = put(h.dir, "b.txt", places);
            read_it(h, p);
            CAPTURE(by, old);
            json::object one{{"old", old}, {"new", long_one}, {"regex", old != "place"}};
            if (by == "path") {
                one["all"] = true;
            }
            CHECK(searched(json::object{{by, by == "path" ? p.string() : std::string("*.txt")},
                                        {"edits", json::array{one}}}) < kMiB);
        }
    }
}

TEST_CASE("edit paths: a codemod across more files than may be open, in one call",
          "[tools][edit]") {
    // Proves one call edits every file of a glob, a dry run first. The limit on open files stands
    // in for a codemod of thousands: a batch that kept each file open would fail here.
    ToolHarness h;
    const lol::test::ScopedRlimit open_files(RLIMIT_NOFILE, 128);
    REQUIRE(open_files.ok());
    for (int i = 0; i < 200; ++i) {
        put(h.dir,
            std::format("src/m{}/f{}.cpp", i % 40, i),
            "#include \"old/api.hpp\"\nold::call();\n");
    }
    put(h.dir, "src/notes.md", "old::call();\n"); // outside the glob
    json::object args{{"paths", "src/**/*.cpp"},
                      {"edits",
                       json::array{json::object{{"old", "old::"}, {"new", "neu::"}},
                                   json::object{{"old", "\"old/"}, {"new", "\"neu/"}}}}};
    args["dry_run"] = true;
    auto r = h.call(lol::tools::edit_tool(), args);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with(
        "dry run: 400 replacements in 200 files, +400 −400; nothing written"));
    CHECK(has(r.content, "\n  src/m0/f0.cpp: 2"));
    CHECK(has(r.content, "The same call without dry_run applies it"));
    CHECK(slurp(h.dir, "src/m0/f0.cpp") == "#include \"old/api.hpp\"\nold::call();\n");
    args.erase("dry_run");
    r = h.call(lol::tools::edit_tool(), args);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("ok: 400 replacements in 200 files"));
    CHECK(has(r.content, "… and 180 more files"));
    CHECK(slurp(h.dir, "src/m7/f7.cpp") == "#include \"neu/api.hpp\"\nneu::call();\n");
    CHECK(slurp(h.dir, "src/notes.md") == "old::call();\n");
    CHECK(h.agent.files.seen(h.dir / "src/m7/f7.cpp"));
}

TEST_CASE("edit paths: all or nothing when one file cannot be written", "[tools][edit]") {
    ToolHarness h;
    put(h.dir, "a.txt", "foo\n");
    const auto b = put(h.dir, "b.txt", "foo\n");
    std::filesystem::create_hard_link(b, h.dir / "b.link");
    json::object args{{"paths", "*.txt"},
                      {"edits", json::array{json::object{{"old", "foo"}, {"new", "baz"}}}}};
    const auto r = h.call(lol::tools::edit_tool(), args);
    CHECK(r.is_error);
    CHECK(has(r.content, "hard links"));
    CHECK(has(r.content, "no file was changed"));
    CHECK(slurp(h.dir, "a.txt") == "foo\n");
    CHECK(slurp(h.dir, "b.txt") == "foo\n");
}

TEST_CASE("edit paths: a file that changed since it was read is edited as it is now",
          "[tools][edit]") {
    // A formatter run over files read earlier refused every codemod after it. The pattern says what
    // changes, in a file never read too; replacing the file whole still needs a read.
    ToolHarness h;
    const auto p = put(h.dir, "b.txt", "foo\n");
    read_it(h, p);
    put(h.dir, "b.txt", "foo bar\n");
    const auto r =
        h.call(lol::tools::edit_tool(),
               json::object{{"paths", "*.txt"},
                            {"edits", json::array{json::object{{"old", "foo"}, {"new", "baz"}}}}});
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "b.txt") == "baz bar\n");
    const json::object whole{{"path", p.string()}, {"content", "baz\n"}};
    const auto blind = h.call(lol::tools::write_tool(), whole);
    CHECK(blind.is_error);
    CHECK(
        has(blind.content, "you do not have all of it as it is now in view. Nothing was written"));
    CHECK(has(blind.content, "\n1: baz bar")); // the read it needs comes with the refusal
    CHECK(slurp(h.dir, "b.txt") == "baz bar\n");
    CHECK_FALSE(h.call(lol::tools::write_tool(), whole).is_error);
    CHECK(slurp(h.dir, "b.txt") == "baz\n");
}

TEST_CASE("edit paths: a lockfile among the files is left out and named", "[tools][edit]") {
    // FT15: one package-lock.json in `**/*.json` refused the whole codemod.
    ToolHarness h;
    put(h.dir, "package.json", R"({"lodash": "1"})");
    put(h.dir, "package-lock.json", R"({"lodash": "1", "x": {"lodash": "2"}})");
    put(h.dir, "web/package.json", R"({"lodash": "1"})");
    put(h.dir, "web/package-lock.json", "{}"); // no match in it: not worth a word
    json::object args{{"paths", "**/*.json"},
                      {"edits", json::array{json::object{{"old", "lodash"}, {"new", "lodash-es"}}}},
                      {"dry_run", true}};
    auto r = h.call(lol::tools::edit_tool(), args);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("dry run: 2 replacements in 2 files"));
    CHECK(has(r.content, "left out, 2 matches: "));
    args.erase("dry_run");
    r = h.call(lol::tools::edit_tool(), args);
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("ok: 2 replacements in 2 files"));
    CHECK(has(r.content, "/package-lock.json is a lockfile"));
    CHECK(has(r.content, "run `npm install`"));
    CHECK_FALSE(has(r.content, "web/package-lock.json"));
    CHECK(slurp(h.dir, "web/package.json") == R"({"lodash-es": "1"})");
    CHECK(slurp(h.dir, "package-lock.json") == R"({"lodash": "1", "x": {"lodash": "2"}})");
    CHECK_FALSE(h.agent.files.seen(h.dir / "package-lock.json"));
    // Nothing but a lockfile matches: an error, which says why.
    args["edits"] = json::array{json::object{{"old", R"("x")"}, {"new", R"("y")"}}};
    r = h.call(lol::tools::edit_tool(), args);
    CHECK(r.is_error);
    CHECK(has(r.content, "nothing was changed"));
    CHECK(has(r.content, "is a lockfile"));
    // Named by itself it is refused, as ever.
    r = h.call(lol::tools::edit_tool(),
               json::object{
                   {"path", (h.dir / "package-lock.json").string()},
                   {"edits",
                    json::array{json::object{{"old", "lodash"}, {"new", "z"}, {"regex", true}}}}});
    CHECK(r.is_error);
}

TEST_CASE("edit: `all` on a file that changed takes no hit that overlaps another",
          "[tools][edit]") {
    // One span was counted for `ana` in `banana`, so the rule of the single match let it through.
    ToolHarness h;
    for (const std::string& pad : {std::string(), std::string(6UZ * 1024 * 1024, '\n')}) {
        const auto p = put(h.dir, "a.txt", "banan\n" + pad);
        read_it(h, p);
        (void)put(h.dir, "a.txt", "banana\n" + pad);
        const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "ana", "x", true));
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(slurp(h.dir, "a.txt").starts_with("banana\n"));
    }
}

TEST_CASE("edit paths: a lockfile's matches count for nothing but the note", "[tools][edit]") {
    ToolHarness h;
    const auto change = [&h](std::string_view second) {
        put(h.dir, "package.json", "foo\n");
        put(h.dir, "package-lock.json", "foobar baz\n");
        return h.call(lol::tools::edit_tool(),
                      {{"paths", "*.json"},
                       {"edits",
                        json::array{json::object{{"old", "foo"}, {"new", "x"}},
                                    json::object{{"old", second}, {"new", "y"}}}}});
    };
    // Two edits that overlap there refused the call: nothing is written there.
    auto r = change("oob");
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "package.json") == "x\n");
    CHECK(slurp(h.dir, "package-lock.json") == "foobar baz\n");
    CHECK(r.content.contains("left out"));
    // An edit that matched there alone was not applied anywhere, and nothing said so.
    r = change("baz");
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.contains("edit 2 matched only in files left out"));
}

TEST_CASE("edit paths: a comma list or a directory is taken as meant", "[tools][edit]") {
    // Both matched no file, a round trip each; grep and glob take them the same way.
    ToolHarness h;
    put(h.dir, "a.txt", "old\n");
    put(h.dir, "src/b.cpp", "old\n");
    put(h.dir, "src/deep/c.cpp", "old\n");
    const auto change = [&](std::string_view paths, std::string_view old, std::string_view with) {
        return h.call(
            lol::tools::edit_tool(),
            {{"paths", paths}, {"edits", json::array{json::object{{"old", old}, {"new", with}}}}});
    };
    auto r = change("a.txt, src/*.cpp", "old", "new");
    INFO(r.content);
    CHECK(r.content.starts_with("ok: 2 replacements in 2 files"));
    CHECK(slurp(h.dir, "src/deep/c.cpp") == "old\n");
    r = change("src", "o", "0");
    CHECK(r.content.starts_with("ok: 1 replacements in 1 files"));
    CHECK(slurp(h.dir, "src/deep/c.cpp") == "0ld\n");
}

TEST_CASE("edit paths: files a regex or any edit cannot reach are left out and said",
          "[tools][edit]") {
    ToolHarness h;
    put(h.dir, "a.txt", "foo\n");
    put(h.dir, "big.txt", std::string(6UZ * 1024 * 1024, 'x') + "\nfoo\n");
    put(h.dir, "pic.txt", std::string("foo\0\1", 5));
    const auto r = h.call(
        lol::tools::edit_tool(),
        json::object{
            {"paths", "*.txt"},
            {"edits", json::array{json::object{{"old", "fo+"}, {"new", "bar"}, {"regex", true}}}}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "bar\n");
    CHECK(has(r.content, "big.txt is over 5 MiB"));
    CHECK(has(r.content, "use a literal old for it"));
    CHECK(has(r.content, "1 binary files not searched"));
}

TEST_CASE("edit: regex replace with groups, in one file or many", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "x = get(1)\r\ny = get(22)\r\n");
    json::object args{
        {"path", p.string()},
        {"edits",
         json::array{json::object{
             {"old", R"(get\((\d+)\))"}, {"new", "fetch($1, cache=True)"}, {"regex", true}}}}};
    auto r = h.call(lol::tools::edit_tool(), args);
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.py") == "x = fetch(1, cache=True)\r\ny = fetch(22, cache=True)\r\n");
    args["edits"] = json::array{json::object{{"old", "(a+)+$"}, {"new", "x"}, {"regex", true}}};
    r = h.call(lol::tools::edit_tool(), args);
    CHECK(r.is_error); // the backtracking guard of grep applies here too
    args["edits"] = json::array{json::object{{"old", "nowhere"}, {"new", "x"}, {"regex", true}}};
    r = h.call(lol::tools::edit_tool(), args);
    CHECK(r.is_error);
    CHECK(has(r.content, "no edit matched"));
}

TEST_CASE("edit: a regex dot stops at the end of the line; (?s) crosses it", "[tools][edit]") {
    // FT3: `.` matched a newline, so `from .*;` ate everything up to the last `;` of the file.
    ToolHarness h;
    const auto regex_edit = [](std::string_view path, std::string_view old) {
        return json::object{
            {"path", path},
            {"edits", json::array{json::object{{"old", old}, {"new", "X;"}, {"regex", true}}}}};
    };
    for (const std::string eol : {"\n", "\r\n"}) {
        // "Å" is C3 85: its second byte is NEL in Latin-1 and must not end a line.
        const auto name = eol == "\n" ? "lf.py" : "crlf.py";
        const auto p =
            put(h.dir, name, "from a import b;" + eol + "keep();" + eol + "from Å import d;" + eol);
        const auto r = h.call(lol::tools::edit_tool(), regex_edit(p.string(), "from .*;"));
        INFO(r.content);
        REQUIRE_FALSE(r.is_error);
        CHECK(slurp(h.dir, name) == "X;" + eol + "keep();" + eol + "X;" + eol);
    }
    const auto p = put(h.dir, "b.py", "from a\nimport b;\n");
    const auto r = h.call(lol::tools::edit_tool(), regex_edit(p.string(), "(?s)from .*;"));
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "b.py") == "X;\n");
}

TEST_CASE("edit: a regex replacement expands only $N, ${N}, $& and $$", "[tools][edit]") {
    // FT14: `\n` in new became a line break, `\d` lost its backslash, `$5` vanished.
    ToolHarness h;
    const auto p = put(h.dir, "a.c", "log(1);\r\nlog(22);\r\n");
    const json::object args{
        {"path", p.string()},
        {"edits",
         json::array{json::object{{"old", R"(log\((\d+)\);)"},
                                  {"new", "printf(\"%d\\n $5 \\d $$ ${1}0 $&\", $1);\nx();"},
                                  {"regex", true}}}}};
    const auto r = h.call(lol::tools::edit_tool(), args);
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.c") == "printf(\"%d\\n $5 \\d $ 10 log(1);\", 1);\r\nx();\r\n"
                                 "printf(\"%d\\n $5 \\d $ 220 log(22);\", 22);\r\nx();\r\n");
}

TEST_CASE("edit: dry_run on one file takes the plan the real call takes", "[tools][edit]") {
    // TS11: dry_run counted 2 matches of a literal old; the same call without it refused them.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x = 1\nx = 1\n");
    read_it(h, p);
    json::object args = one_edit(p, "x = 1", "x = 2");
    args["dry_run"] = true;
    auto r = h.call(lol::tools::edit_tool(), args);
    CHECK(r.is_error);
    CHECK(has(r.content, "matches 2 places"));
    args.erase("dry_run");
    CHECK(has(h.call(lol::tools::edit_tool(), args).content, "matches 2 places"));
    args = one_edit(p, "x = 1\nx", "y = 1\nx");
    args["dry_run"] = true;
    r = h.call(lol::tools::edit_tool(), args);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content == "dry run: 1 edits, +2 −2; nothing written\nThe same call without dry_run "
                       "applies it.");
    CHECK(slurp(h.dir, "a.txt") == "x = 1\nx = 1\n");
}

TEST_CASE("edit paths: an edit that matched nothing is named", "[tools][edit]") {
    // FT16: two edits, one absent everywhere: the result said nothing of it.
    ToolHarness h;
    put(h.dir, "a.txt", "foo\n");
    put(h.dir, "b.txt", "foo\n");
    const auto r =
        h.call(lol::tools::edit_tool(),
               json::object{{"paths", "*.txt"},
                            {"edits",
                             json::array{json::object{{"old", "foo"}, {"new", "bar"}},
                                         json::object{{"old", "absent"}, {"new", "x"}}}}});
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "edit 2 matched nothing in any file"));
    CHECK(slurp(h.dir, "a.txt") == "bar\n");
}

TEST_CASE("edit: a mistyped path names the near one", "[tools][edit]") {
    ToolHarness h;
    put(h.dir, "src/config.cpp", "x\n");
    const auto r = h.call(lol::tools::edit_tool(), one_edit(h.dir / "src/confg.cpp", "x", "y"));
    CHECK(r.is_error);
    CHECK(has(r.content, "does not exist; did you mean " + (h.dir / "src/config.cpp").string()));
}

TEST_CASE("edit: a match plan too big to hold is refused, nothing written", "[tools][edit]") {
    ToolHarness h;
    const std::string xs(2UZ * 1024 * 1024, 'x'); // 2 M one-byte matches
    put(h.dir, "x.txt", xs);
    auto r = h.call(lol::tools::edit_tool(),
                    json::object{{"paths", "x.txt"},
                                 {"edits", json::array{json::object{{"old", "x"}, {"new", "y"}}}}});
    CHECK(r.is_error);
    CHECK(has(r.content, "more than 1000000 matches"));
    CHECK(has(r.content, "sed -i"));
    CHECK(slurp(h.dir, "x.txt") == xs);
    // One expansion far past the budget (a 1 MiB capture, 20,000 times: 20 GiB) is refused at
    // the first byte past it, neither held nor formatted to the end: formatted to its end it
    // would take minutes. The bound is wide: a sanitizer leg on a shared runner is slow.
    put(h.dir, "z.txt", std::string(1024UZ * 1024, 'a'));
    std::string copies;
    for (int i = 0; i < 20'000; ++i) {
        copies += "$1";
    }
    const auto started = std::chrono::steady_clock::now();
    r = h.call(lol::tools::edit_tool(),
               json::object{
                   {"paths", "z.txt"},
                   {"edits",
                    json::array{json::object{{"old", "(a+)"}, {"new", copies}, {"regex", true}}}}});
    const auto took = std::chrono::steady_clock::now() - started;
    INFO(std::chrono::duration_cast<std::chrono::milliseconds>(took).count() << " ms");
    CHECK(took < std::chrono::seconds(60));
    CHECK(r.is_error);
    CHECK(has(r.content, "MiB of replacement text"));
    CHECK(std::filesystem::file_size(h.dir / "z.txt") == 1024UZ * 1024);
    // A constant regex replacement is held once, however often it applies.
    put(h.dir, "y.txt", std::string(10'000, 'x'));
    r = h.call(
        lol::tools::edit_tool(),
        json::object{{"paths", "y.txt"},
                     {"edits",
                      json::array{json::object{
                          {"old", "x"}, {"new", std::string(1024, 'z')}, {"regex", true}}}}});
    REQUIRE_FALSE(r.is_error);
    CHECK(std::filesystem::file_size(h.dir / "y.txt") == 10'000UZ * 1024);
}

TEST_CASE("edit: path and paths are exclusive, one is required", "[tools][edit]") {
    ToolHarness h;
    const json::array edits{json::object{{"old", "a"}, {"new", "b"}}};
    CHECK(h.call(lol::tools::edit_tool(), json::object{{"edits", edits}}).is_error);
    CHECK(h.call(lol::tools::edit_tool(),
                 json::object{{"path", "a"}, {"paths", "*"}, {"edits", edits}})
              .is_error);
    CHECK(has(h.call(lol::tools::edit_tool(), json::object{{"paths", "*.none"}, {"edits", edits}})
                  .content,
              "no files match"));
}

TEST_CASE("edit: overlapping edits are refused, nothing written", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "abcdef\n");
    read_it(h, p);
    const json::object args{{"path", p.string()},
                            {"edits",
                             json::array{json::object{{"old", "abcd"}, {"new", "1"}},
                                         json::object{{"old", "cdef"}, {"new", "2"}}}}};
    const auto r = h.call(lol::tools::edit_tool(), args);
    CHECK(r.is_error);
    CHECK(has(r.content, "overlap"));
    CHECK(slurp(h.dir, "a.txt") == "abcdef\n");
}

TEST_CASE("edit: a failing edit in the list writes none of them", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "one\ntwo\n");
    read_it(h, p);
    const json::object args{{"path", p.string()},
                            {"edits",
                             json::array{json::object{{"old", "one"}, {"new", "1"}},
                                         json::object{{"old", "three"}, {"new", "3"}}}}};
    CHECK(h.call(lol::tools::edit_tool(), args).is_error);
    CHECK(slurp(h.dir, "a.txt") == "one\ntwo\n");
}

TEST_CASE("edit: a file that changed since it was read takes a unique exact match, and says so",
          "[tools][edit]") {
    // edit, run the formatter, edit: the second edit was refused until the whole file was read
    // again, while a file never read took it.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "one\ntwo\n");
    read_it(h, p);
    put(h.dir, "a.txt", "one\n  two\nthree\n");
    auto r = h.call(lol::tools::edit_tool(), one_edit(p, "one", "1"));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "1\n  two\nthree\n"); // the other change is kept
    CHECK(has(r.content, "had changed on disk since you last saw it"));
    CHECK(has(r.content, "read it again for what else changed"));
    // The rest of it is still unread: no whole-file write over it.
    r = h.call(lol::tools::write_tool(),
               json::object{{"path", p.string()}, {"content", "1\ntwo\n"}});
    CHECK(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "1\n  two\nthree\n");
    read_it(h, p);
    CHECK_FALSE(h.call(lol::tools::write_tool(),
                       json::object{{"path", p.string()}, {"content", "1\ntwo\n"}})
                    .is_error);
}

TEST_CASE("edit: a changed file takes nothing looser than one exact match", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "one\n");
    read_it(h, p);
    put(h.dir, "a.txt", "one\none\n    two();\n");
    CHECK(h.call(lol::tools::edit_tool(), one_edit(p, "one", "x", true)).is_error);
    const auto loose = h.call(lol::tools::edit_tool(), one_edit(p, "two(); \n", "x\n"));
    CHECK(loose.is_error);
    CHECK(has(loose.content, "only a unique exact match may edit this file"));
    CHECK(slurp(h.dir, "a.txt") == "one\none\n    two();\n");
}

TEST_CASE("edit: a symlink to a protected file is refused", "[tools][edit]") {
    ToolHarness h;
    (void)put(h.dir, ".git/config", "[core]\n");
    std::filesystem::create_symlink(h.dir / ".git/config", h.dir / "notes.txt");
    const auto r = h.call(lol::tools::edit_tool(), one_edit(h.dir / "notes.txt", "[core]", "[x]"));
    CHECK(r.is_error);
    CHECK(has(r.content, "resolves to"));
    CHECK(slurp(h.dir, ".git/config") == "[core]\n");
}

TEST_CASE("edit: a never-read file takes only a unique exact match", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "int  a;\nint b;\n");
    CHECK(h.call(lol::tools::edit_tool(), one_edit(p, "int a;\n", "int c;\n")).is_error);
    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "int b;", "int d;")).is_error);
    CHECK(slurp(h.dir, "a.txt") == "int  a;\nint d;\n");
}

TEST_CASE("edit: multiple edits against the original, with counts", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "a\nb\nc\nd\n");
    read_it(h, p);
    const json::object args{{"path", p.string()},
                            {"edits",
                             json::array{json::object{{"old", "a\n"}, {"new", "A\nA2\n"}},
                                         json::object{{"old", "c\n"}, {"new", ""}}}}};
    const auto r = h.call(lol::tools::edit_tool(), args);
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "ok: 2 edits, +2 −2");
    CHECK(slurp(h.dir, "a.txt") == "A\nA2\nb\nd\n");
    // a second edit right after its own write is fresh
    CHECK_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "d", "D")).is_error);
}

TEST_CASE("edit: whitespace rung shifts new by the file's indentation, or refuses",
          "[tools][edit]") {
    // FT6: `new` was written at the model's indentation, not the file's.
    ToolHarness h;
    auto p = put(h.dir, "a.py", "class A:\n    def f(self):\n        return 1\n");
    read_it(h, p);
    auto r = h.call(
        lol::tools::edit_tool(),
        one_edit(p, "def f(self):\n    return 1\n", "def f(self):\n    x = 2\n\n    return x\n"));
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "ignoring indentation"));
    CHECK(has(r.content, "re-indented"));
    CHECK(slurp(h.dir, "a.py") ==
          "class A:\n    def f(self):\n        x = 2\n\n        return x\n");
    // One level too deep: removed again.
    p = put(h.dir, "b.py", "def g():\n    return 1\n");
    read_it(h, p);
    r = h.call(lol::tools::edit_tool(),
               one_edit(p, "    def g():\n        return 1\n", "    def g():\n        return 2\n"));
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "b.py") == "def g():\n    return 2\n");
    // Tabs in the file, spaces in old: tabs in what is written.
    p = put(h.dir, "c.py", "\tif x:\n\t\ty()\n");
    read_it(h, p);
    r = h.call(lol::tools::edit_tool(),
               one_edit(p, "    if x:\n        y()\n", "    if x:\n        z()\n"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "c.py") == "\tif x:\n\t\tz()\n");
    // Lines shifted by different amounts: refused with the lines to copy, nothing written.
    p = put(h.dir, "d.py", "def f():\n    return 1\n");
    read_it(h, p);
    r = h.call(lol::tools::edit_tool(),
               one_edit(p, "def f():\n  return 1\n", "def f():\n    return 2\n"));
    CHECK(r.is_error);
    CHECK(has(r.content, "no uniform way"));
    CHECK(r.content.ends_with("copy them exactly:\n2:     return 1"));
    CHECK(slurp(h.dir, "d.py") == "def f():\n    return 1\n");
}

TEST_CASE("edit: a loose match writes no line anew that the model left as it was",
          "[tools][edit]") {
    // `old` quoted with other blanks took the file's along: a string lost a space, a Markdown line
    // its break, a table its columns.
    ToolHarness h;

    struct Case {
        std::string_view file;
        std::string_view old;
        std::string_view with;
        std::string_view after; // empty: refused, with the file's line
    };

    const std::vector<Case> cases{
        {"print(\"a  b\")\nfoo()\n",
         "print(\"a b\")\nfoo()\n",
         "print(\"a b\")\nbar()\n",
         "print(\"a  b\")\nbar()\n"},
        {"line one  \nline two\n",
         "line one\nline two",
         "line one\nline 2",
         "line one  \nline 2\n"},
        {"| a    | b  |\n| c    | d  |\nend\n",
         "| a | b |\n| c | d |\n",
         "| a | b |\n| c | e |\n",
         "| a    | b  |\n| c    | e  |\nend\n"},
        // Between two changes, in a line that goes one deeper, in one that moves.
        {"a = 1\ns = \"x  y\"  \nb = 1\n",
         "a = 1\ns = \"x y\"\nb = 1\n",
         "a = 2\ns = \"x y\"\nb = 2\n",
         "a = 2\ns = \"x  y\"  \nb = 2\n"},
        {"s = \"a  b\"\nt()\n",
         "s = \"a b\"\nt()\n",
         "if x:\n    s = \"a b\"\n    t()\n",
         "if x:\n    s = \"a  b\"\n    t()\n"},
        {"p(\"a  b\")\nq()\n", "p(\"a b\")\nq()\n", "q()\np(\"a b\")\n", "q()\np(\"a  b\")\n"},
        {"\tp(\"a  b\")\n\tq()\n",
         "    p(\"a b\")\n    q()\n",
         "    p(\"a b\")\n    r()\n",
         "\tp(\"a  b\")\n\tr()\n"},
        // In a line that changes: before and after the change, with a new line above it.
        {"x  = f(1)  # one\n",
         "x = f(1) # one\n",
         "# note\nx = f(2) # one\n",
         "# note\nx  = f(2)  # one\n"},
        // The change takes the blanks in and `new` repeats them: nobody can say which are meant.
        {"log(\"a  b\", 1)\n", "log(\"a b\", 1)\n", "say(\"a b\", 2)\n", ""},
        {"x()\ns = \"a  b\"\n", "x()\ns = \"a b\"\n", "t = [\"a b\", 1]\n", ""},
        // It repeats nothing of them.
        {"log(\"a  b\", 1)\n", "log(\"a b\", 1)\n", "pass\n", "pass\n"},
        {"\u201ca\u201d\nx = 1\n\u201cb\u201d\ny = 1\n",
         "\"a\"\nx = 1\n\"b\"\ny = 1\n",
         "\"a\"\nx = 2\n\"b\"\ny = 2\n",
         "\u201ca\u201d\nx = 2\n\u201cb\u201d\ny = 2\n"},
    };
    for (const auto& c : cases) {
        const auto p = put(h.dir, "a.txt", c.file);
        read_it(h, p);
        const auto r = h.call(lol::tools::edit_tool(), one_edit(p, c.old, c.with));
        INFO(c.file << "->\n" << c.with << "=>\n" << r.content);
        CHECK(r.is_error == c.after.empty());
        CHECK(slurp(h.dir, "a.txt") == (c.after.empty() ? c.file : c.after));
        CHECK((!r.is_error || has(r.content, "a  b")));
    }
}

TEST_CASE("edit: an old that an all:true edit writes in many places is not unique",
          "[tools][edit]") {
    // [{foo -> bar, all}, {bar -> baz}] on three `foo` gave three `baz`.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "foo\nfoo\nfoo\n");
    read_it(h, p);
    json::object second{{"old", "bar"}, {"new", "baz"}};
    const auto call = [&] {
        return h.call(
            lol::tools::edit_tool(),
            json::object{{"path", p.string()},
                         {"edits",
                          json::array{json::object{{"old", "foo"}, {"new", "bar"}, {"all", true}},
                                      second}}});
    };
    auto r = call();
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(has(r.content, "all:true"));
    CHECK(slurp(h.dir, "a.txt") == "foo\nfoo\nfoo\n");
    second["all"] = true;
    r = call();
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "baz\nbaz\nbaz\n");
}

TEST_CASE("edit: an old that an earlier edit writes and the file has in another way is refused",
          "[tools][edit]") {
    // `&lt;tag&gt;` is what the first edit writes, and it may stand for the file's `<tag>`. Either
    // guess was wrong for somebody.
    ToolHarness h;

    struct Case {
        std::string_view file;
        std::string_view first;
        std::string_view second;
        std::string_view there; // named in the refusal
    };

    const std::vector<Case> cases{
        {"x\n<tag>\n", "&lt;tag&gt;", "&lt;tag&gt;", "line 2: <tag>"},
        {"x\nfoo\n", "2: foo", "2: foo", "line 2: foo"},
        {"x\nbar baz\n", "bar  baz", "bar  baz", "line 2: bar baz"},
        {"x\nit\u2019s\n", "it's", "it's", "line 2: it\u2019s"},
    };
    for (const auto& c : cases) {
        const auto p = put(h.dir, "a.txt", c.file);
        read_it(h, p);
        const auto r =
            h.call(lol::tools::edit_tool(),
                   json::object{{"path", p.string()},
                                {"edits",
                                 json::array{json::object{{"old", "x"}, {"new", c.first}},
                                             json::object{{"old", c.second}, {"new", "y"}}}}});
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(has(r.content, "edit 2: old is in what edit 1 writes"));
        CHECK(has(r.content, c.there));
        CHECK(slurp(h.dir, "a.txt") == c.file);
    }
}

TEST_CASE("edit: a typographic match takes no character nobody sees along", "[tools][edit]") {
    ToolHarness h;
    const auto edited = [&h](std::string_view file, std::string_view old, std::string_view with) {
        const auto p = put(h.dir, "a.txt", file);
        read_it(h, p);
        const auto r = h.call(lol::tools::edit_tool(), one_edit(p, old, with));
        INFO(r.content);
        CHECK_FALSE(r.is_error);
        return slurp(h.dir, "a.txt");
    };
    const std::string file = "\u201ca\u201d\u200Bnext\n";
    CHECK(edited(file, "\"a\"", "b") == "b\u200Bnext\n");
    CHECK(edited(file, "\"a\"next", "bnext") == "b\u200Bnext\n");
    CHECK(edited(file, "\"a\"", "\"ab\"") == "\u201cab\u201d\u200Bnext\n");
    CHECK(edited("\u00e9\u2019\u200B\n", "\u00e9'", "\u00e8'") == "\u00e8\u2019\u200B\n");
    // One that `old` holds is the model's to change, and nothing beside it.
    CHECK(edited(file, "\"a\"\u200Bnext", "\"a\"next") == "\u201ca\u201dnext\n");
    CHECK(edited(file, "\"a\"\u200B", "\"a\"") == "\u201ca\u201dnext\n");
    CHECK(edited(file, "\"a\"\u200B", "\"b\"\u200B") == "\u201cb\u201d\u200Bnext\n");
    CHECK(edited("\u200Bit\u2019s\n", "\u200Bit's", "it's") == "it\u2019s\n");
    CHECK(edited("it\u2019s co\u00ADop\n", "it's co\u00ADop", "it's coop") == "it\u2019s coop\n");
    CHECK(edited("it\u2019s\u200B\u200C ok\n", "it's\u200C ok", "it's ok") ==
          "it\u2019s\u200B ok\n");
    CHECK(edited("it\u2019s ok\n", "it's", "it's\u200B") == "it\u2019s\u200B ok\n");
    CHECK(edited("x \u201ca\u201d\u200B\ny \u201cb\u201d\n",
                 "x \"a\"\u200B\ny \"b\"\n",
                 "x \"a\"\ny \"b\"\n") == "x \u201ca\u201d\ny \u201cb\u201d\n");
}

TEST_CASE("edit: an edit that changes no byte is never ok", "[tools][edit]") {
    ToolHarness h;
    // What `old` has too much is not in the file, or `new` is what stands there.
    for (const auto& [file, old, with] : std::vector<std::array<std::string_view, 3>>{
             {"it\u2019s ok\n", "it's\u200B ok", "it's ok"},
             {"a  b\n", "a b\n", "a  b\n"},
             {"a  \n", "a\n", "a  \n"}}) {
        const auto p = put(h.dir, "a.txt", file);
        read_it(h, p);
        const auto r = h.call(lol::tools::edit_tool(), one_edit(p, old, with));
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(has(r.content, "nothing to change"));
        CHECK(slurp(h.dir, "a.txt") == file);
    }
    const auto p = put(h.dir, "a.txt", "a  b\nx\n");
    read_it(h, p);
    auto r = h.call(lol::tools::edit_tool(),
                    json::object{{"path", p.string()},
                                 {"edits",
                                  json::array{json::object{{"old", "a b\n"}, {"new", "a  b\n"}},
                                              json::object{{"old", "x"}, {"new", "y"}}}}});
    INFO(r.content);
    CHECK(r.content.starts_with("ok: 1 edits, +1 \u22121\nedit 1 changes nothing"));
    CHECK(slurp(h.dir, "a.txt") == "a  b\ny\n");
    // A codemod that ran before.
    const auto twice = [&h](std::string_view old, std::string_view with) {
        return h.call(lol::tools::edit_tool(),
                      json::object{{"path", "a.txt"},
                                   {"edits",
                                    json::array{json::object{
                                        {"old", old}, {"new", with}, {"regex", true}}}}});
    };
    CHECK(twice("(a) +(b)|(y)", "$1  $2$3").content.starts_with("ok: 1 replacements"));
    CHECK(slurp(h.dir, "a.txt") == "a  b\n  y\n");
    r = twice("(a) +(b)", "$1  $2");
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(has(r.content, "is already what new writes"));
}

TEST_CASE("edit: a regex never takes one character for another", "[tools][edit]") {
    // Two characters the pattern does not name look the same to the engine: `(.)\\1` rewrote
    // `\u00e9\u00f6`.
    ToolHarness h;

    struct Case {
        std::string file;
        std::string old;
        std::string after; // each match as `#`; empty: refused, nothing written
    };

    std::string many;
    for (char32_t c = 0; c < 40; ++c) {
        many += "\xD0";
        many += static_cast<char>(0x90 + c);
    }
    const std::string many_and = many + " 'x' oo\n";
    // Plain words are matched by bytes as well as by characters, however many they are.
    std::string words;
    for (std::size_t i = 0; i < many.size(); i += 4) {
        words += (i == 0 ? "" : "|") + many.substr(i, 4);
    }
    const std::vector<Case> cases{
        {many, "(" + words + "|a+)$", many.substr(0, many.size() - 4) + "#"},
        {many, "(?:" + words + "){2}$", many.substr(0, many.size() - 8) + "#"},
        {many, words + "+", ""}, // the `+` is for a character
        {many, words + "|[\u0436]", ""},
        {"\u00e9\u00f6 \u00e9\u00e9 oo\n", "(.)\\1", "\u00e9\u00f6 # #\n"},
        {"\u00e9\u00f6 \u00e9\u00e9\n", "(?<c>.)\\k<c>", "\u00e9\u00f6 #\n"},
        {"\u00e9\u00f6 \u00e9\u00e9\n", "(.)\\g{1}", "\u00e9\u00f6 #\n"},
        {"\u00c9\u00e9 \u00c9\u00f6\n", "(?i)(.)\\1", "# \u00c9\u00f6\n"},
        // More characters than there are bytes for: what the match holds must tell.
        {many, "(.)\\1", ""},
        // Case ignored in a part of a pattern that refers back.
        {"\u00c9\u00e9 oo\n", "(?i)(?-i)(.)\\1", ""},
        {"\u00c9\u00e9 oo\n", "(.)(?i:\\1)", ""},
        {"Oo oo\n", "(?i)(?-i)(.)\\1", "Oo #\n"},
        {"\\\u00c9\u00e9 \\oo\n", "\\\\(?i:(.)\\1)", ""}, // the group is not escaped
        {"\u00e9\u00e9(i:\n", "(.)\\1\\(?i:", "#\n"}, // this one is: a bracket that may be there
        {many_and, "(['\"])x\\1", many + " # oo\n"},
        {many_and, "(.)\\1$", many + " 'x' #\n"},
        {many_and, "(o)(?!\\1)", ""},                    // no match says nothing here
        {many_and, "(?:(.)\\1)+$", ""},                  // nor does the last of several captures
        {many_and, "(.)\\1*+$", ""},                     // nor a match that gives nothing back
        {"\xE9 'x' oo\n", "(['\"])x\\1", "\xE9 # oo\n"}, // Latin-1
        {"oo\n", "(.)\\1", "#\n"},
        // Escapes that look into the bytes, or mean something else to this engine.
        {"\u00e9 Hello\n", "\\p{L}+", ""},
        {"\u00e9 Hello\n", "[\\p{L}]+", ""},
        {"A2014 \u2014\n", "\\u2014", ""},
        {"\u00e9a\n", "\\x80", ""},
        {"a\u00e9\u0436\n", "[\\x80-\\xFF]", ""},
        {"a\u00e9\u0436\n", "[\\x{80}-\\x{FF}]", ""},
        {"a\u00e9\u0436\n", "\\0351", ""},
        {"a\u00e9\u0436\n", "[^\\x00-\\x7F]", "a##\n"},
        {"a\u00e9\u0436\n", "[^\\0a\\x{0A}]", "a##\n"},
        {"\u00e9\u2014x\n\u00e9\n", "\u00e9\\R", "\u00e9\u2014x\n#"},
        // A word ends where a word ends.
        {"caf\u00e9 caf\n", "\\<caf\\>", "caf\u00e9 #\n"},
        {"\u00e9caf caf\u00e9\n", "\\<caf", "\u00e9caf #\u00e9\n"},
        {"\u00c9\u00e9\u00f6\n", "(?i)\u00e9", "##\u00f6\n"},
        {"\u00c9\u00e9\u00f6\n", "(?i)[^\u00e9\\n]", "\u00c9\u00e9#\n"},
        {"\u00c9\u00e9\n", "a|(?i:\u00e9)", ""}, // case ignored in a part
        {"\u00e9 a.b\\w axb\n", "\\Qa.b\\w\\E", "\u00e9 # axb\n"},
        {"\u00e9 \\p{L} L\n", "\\Q\\p{L}\\E", "\u00e9 # L\n"},
        {many, many + "(.)", ""}, // over 31 of its own: matched by bytes, it cut one in half
    };
    for (const auto& c : cases) {
        (void)put(h.dir, "a.txt", c.file);
        const auto r =
            h.call(lol::tools::edit_tool(),
                   json::object{
                       {"path", "a.txt"},
                       {"edits",
                        json::array{json::object{{"old", c.old}, {"new", "#"}, {"regex", true}}}}});
        INFO(c.old << " on " << c.file << ": " << r.content);
        CHECK(r.is_error == c.after.empty());
        CHECK(slurp(h.dir, "a.txt") == (c.after.empty() ? c.file : c.after));
    }
}

TEST_CASE("edit paths: a file without a match stops no backreference", "[tools][edit]") {
    // One file with a Russian alphabet in a comment refused a codemod over the whole tree.
    ToolHarness h;
    std::string many = "// ";
    for (char32_t c = 0; c < 40; ++c) {
        many += "\xD0";
        many += static_cast<char>(0x90 + c);
    }
    (void)put(h.dir, "src/a.ts", "import x from 'lodash'\n");
    (void)put(h.dir, "src/b.ts", many + "\n");
    (void)put(h.dir, "src/c.ts", "// caf\xE9\n");
    const auto r = h.call(lol::tools::edit_tool(),
                          json::object{{"paths", "src/**/*.ts"},
                                       {"edits",
                                        json::array{json::object{{"old", "(['\"])lodash\\1"},
                                                                 {"new", "$1lodash-es$1"},
                                                                 {"regex", true}}}}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "src/a.ts") == "import x from 'lodash-es'\n");
}

TEST_CASE("edit: a regex finds the first line of a file with a BOM", "[tools][edit]") {
    ToolHarness h;
    (void)put(h.dir, "a.cs", "\xEF\xBB\xBFusing A;\r\nusing B;\r\n");
    const auto r = h.call(
        lol::tools::edit_tool(),
        json::object{
            {"path", "a.cs"},
            {"edits",
             json::array{json::object{{"old", "^using"}, {"new", "import"}, {"regex", true}}}}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.cs") == "\xEF\xBB\xBFimport A;\r\nimport B;\r\n");
}

TEST_CASE("edit: an old that an earlier edit of the call writes changes what that one writes",
          "[tools][edit]") {
    // Seen in a run: edit 2 replaced a part of the test edit 1 had just added, and both were lost.
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "def a():\n    pass\n");
    read_it(h, p);
    const auto two = [&p](std::string_view old, std::string_view with) {
        return json::object{
            {"path", p.string()},
            {"edits",
             json::array{json::object{{"old", "    pass\n"},
                                      {"new", "    pass\n\ndef b():\n    check(13)\n"}},
                         json::object{{"old", old}, {"new", with}}}}};
    };
    auto r = h.call(lol::tools::edit_tool(), two("check(14)", "check(15)"));
    CHECK(r.is_error); // in neither: a miss like any other
    CHECK(slurp(h.dir, "a.py") == "def a():\n    pass\n");
    r = h.call(lol::tools::edit_tool(), two("    check(13)", "    check(14)"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "ok: 1 edits, +4 −1\nedit 2 changed what edit 1 writes");
    CHECK(slurp(h.dir, "a.py") == "def a():\n    pass\n\ndef b():\n    check(14)\n");
}

TEST_CASE("edit: an old that is in another file the agent saw names that file", "[tools][edit]") {
    // Seen in two runs: one edit of four was for another file. "none of its lines occur in the
    // file; read the file again" sent the agent to read what it had read.
    ToolHarness h;
    const auto cli = put(h.dir, "src/cli.py", "import setup\nrun()\n");
    const auto setup = put(h.dir, "setup.py", "entry_points={'x': ['a.b:main']},\r\nz\r\n");
    read_it(h, setup);
    read_it(h, cli);
    auto r =
        h.call(lol::tools::edit_tool(), one_edit(cli, "entry_points={'x': ['a.b:main']},\nz", "y"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content ==
          "edit 1: `old` is not in this file but in setup.py: send it there, in a call "
          "of its own");
    r = h.call(lol::tools::edit_tool(), one_edit(cli, "entry_points={'y'", "y"));
    CHECK(has(r.content, "`old` not found"));
    // Close to a place in this file too: both are said.
    const auto twin = put(h.dir, "src/twin.py", "import setup\nrun(verbose=True)\n");
    read_it(h, twin);
    r = h.call(lol::tools::edit_tool(), one_edit(cli, "import setup\nrun(verbose=True)", "y"));
    CHECK(has(r.content, "the closest region is lines 1-2"));
    CHECK(has(r.content, "\n(`old` as you sent it is in src/twin.py)\n"));
}

TEST_CASE("edit: an omission placeholder in new is refused, one that was there stays",
          "[tools][edit]") {
    // write refused it, edit put it in the place of the code it stood for.
    ToolHarness h;
    const auto p = put(h.dir, "a.ts", "f() {\n  a();\n  b();\n}\n// ... rest of the API\ng();\n");
    read_it(h, p);
    auto r = h.call(lol::tools::edit_tool(),
                    one_edit(p, "  a();\n  b();\n", "  // ... existing code ...\n  c();\n"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.starts_with("edit 1: line 1 of new is an omission placeholder"));
    r = h.call(lol::tools::edit_tool(),
               one_edit(p, "// ... rest of the API\ng();", "// ... rest of the API\nh();"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.ts").ends_with("// ... rest of the API\nh();\n"));
}

TEST_CASE("edit: the same edit sent twice is that edit", "[tools][edit]") {
    // "edits 1 and 2 overlap; merge them into one edit": one turn more for nothing.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "one\ntwo\n");
    read_it(h, p);
    auto args = one_edit(p, "two", "2");
    auto& edits = args["edits"].as_array();
    const json::value again = edits.front();
    edits.push_back(again);
    const auto r = h.call(lol::tools::edit_tool(), args);
    INFO(r.content);
    CHECK(r.content == "ok: 1 edits, +1 −1");
    CHECK(slurp(h.dir, "a.txt") == "one\n2\n");
}

TEST_CASE("edit: a loose match in a file not read shows the lines to copy", "[tools][edit]") {
    // "read it first" cost a read and one more edit; the lines that differ are enough for the edit.
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "def f():\n    x = 1  \n    return x\n");
    const auto edit =
        one_edit(p, "def f():\n    x = 1\n    return x\n", "def f():\n    return 1\n");
    auto r = h.call(lol::tools::edit_tool(), edit);
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content ==
          "edit 1: only a unique exact match may edit this file: you have not read it. "
          "These lines are different in the file, copy them exactly:\n2:     x = 1  ");
    CHECK_FALSE(
        h.call(lol::tools::edit_tool(),
               one_edit(p, "def f():\n    x = 1  \n    return x\n", "def f():\n    return 1\n"))
            .is_error);
    CHECK(slurp(h.dir, "a.py") == "def f():\n    return 1\n");
}

TEST_CASE("edit: a regex takes a character whole, whatever its bytes", "[tools][edit]") {
    // `caf.` matched one byte of the é and left the other: the file was no text any more.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "caf\u00e9 \u2014 na\u00efve\r\ncafe\r\n");
    const auto regex = [&](std::string_view old, std::string_view with) {
        return h.call(lol::tools::edit_tool(),
                      json::object{{"path", p.string()},
                                   {"edits",
                                    json::array{json::object{
                                        {"old", old}, {"new", with}, {"regex", true}}}}});
    };
    auto r = regex("caf(.)", "tea$1");
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "tea\u00e9 \u2014 na\u00efve\r\nteae\r\n");
    CHECK_FALSE(regex("\\b(\\w+)ve\\b", "[$1|$&]").is_error);
    CHECK(slurp(h.dir, "a.txt") == "tea\u00e9 \u2014 [na\u00ef|na\u00efve]\r\nteae\r\n");
    CHECK_FALSE(regex("[^\\x00-\\x7f]", "?").is_error);
    CHECK(slurp(h.dir, "a.txt") == "tea? ? [na?|na?ve]\r\nteae\r\n");
    // A quantifier is for the character, in a file of ASCII as well.
    const auto ascii = put(h.dir, "b.txt", "cafs cafe\n");
    const auto r2 = h.call(
        lol::tools::edit_tool(),
        json::object{
            {"path", ascii.string()},
            {"edits",
             json::array{json::object{{"old", "caf\u00e9?s"}, {"new", "bars"}, {"regex", true}}}}});
    INFO(r2.content);
    CHECK_FALSE(r2.is_error);
    CHECK(slurp(h.dir, "b.txt") == "bars cafe\n");
}

TEST_CASE("edit: CRLF file keeps CRLF, BOM kept, untouched lines byte-identical", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir,
                       "w.txt",
                       "\xEF\xBB\xBF"
                       "one\r\ntwo\r\nthree\r\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "two\nthree", "2\n3"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "w.txt") == "\xEF\xBB\xBF"
                                   "one\r\n2\r\n3\r\n");
}

TEST_CASE("edit: a regex finds the lines of a CRLF file as it finds an LF file's",
          "[tools][edit]") {
    // `\nusing B;` left the CR before it and wrote `\r\r\n`, with "ok"; `using B;\n` found
    // nothing.
    struct Row {
        const char* old;
        const char* with;
    };

    for (const auto& row : {Row{R"(\nusing B;)", "\nusing Z;"},
                            Row{R"(using B;\n)", ""},
                            Row{R"(\n{3,})", "\n\n"},
                            Row{R"((int x;)\n)", "$1\n  int w;\n"},
                            Row{R"(\s*\n\})", "\n\n}"},
                            Row{R"(;\s*$)", ";"},
                            Row{R"(\s+$)", ""},
                            Row{R"([^;]+;\n)", ""},
                            Row{R"(é;\n(\w))", "è;\n\n$1"},
                            Row{R"(;\r?\n)", ".\n"}}) {
        CAPTURE(row.old);
        const std::string lf = "using A;\nusing B;\n\n\nclass C {\n  int x;\n  é;\nint y;\n}\n";
        std::string crlf;
        for (const char c : lf) {
            crlf += c == '\n' ? "\r\n" : std::string(1, c);
        }
        ToolHarness h;
        (void)put(h.dir, "lf.cs", lf);
        (void)put(h.dir, "crlf.cs", crlf);
        const auto r = h.call(
            lol::tools::edit_tool(),
            json::object{
                {"paths", "*.cs"},
                {"edits",
                 json::array{json::object{{"old", row.old}, {"new", row.with}, {"regex", true}}}}});
        INFO(r.content);
        REQUIRE_FALSE(r.is_error);
        CHECK(has(r.content, " in 2 files"));
        std::string want;
        for (const char c : slurp(h.dir, "lf.cs")) {
            want += c == '\n' ? "\r\n" : std::string(1, c);
        }
        CHECK(slurp(h.dir, "crlf.cs") == want);
    }
}

TEST_CASE("edit: an escaped quote in a regex is the quote", "[tools][edit]") {
    // Boost has the end of the text for \' and its start for \`: nothing matched.
    ToolHarness h;
    const auto p = put(h.dir, "a.js", "import x from 'lodash';\nconst y = `z`;\n");
    const auto r = h.call(
        lol::tools::edit_tool(),
        json::object{
            {"path", p.string()},
            {"edits",
             json::array{json::object{{"old", R"(\'lodash\')"}, {"new", "\"l\""}, {"regex", true}},
                         json::object{{"old", R"(\`z\`)"}, {"new", "0"}, {"regex", true}}}}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.js") == "import x from \"l\";\nconst y = 0;\n");
}

TEST_CASE("edit: paths takes a directory in brackets by its name", "[tools][edit]") {
    ToolHarness h;
    (void)put(h.dir, "app/[slug]/page.tsx", "old\n");
    (void)put(h.dir, "app/s/page.tsx", "old\n");
    const auto r =
        h.call(lol::tools::edit_tool(),
               json::object{{"paths", "app/[slug]/*.tsx"},
                            {"edits", json::array{json::object{{"old", "old"}, {"new", "new"}}}}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "app/[slug]/page.tsx") == "new\n");
    CHECK(slurp(h.dir, "app/s/page.tsx") == "old\n");
}

TEST_CASE("edit: paths that match only what an ignore rule hides say so", "[tools][edit]") {
    ToolHarness h;
    (void)put(h.dir, ".gitignore", "conf/\n");
    (void)put(h.dir, "conf/app.yml", "old\n");
    REQUIRE_FALSE(
        h.call(lol::tools::bash_tool(), {{"command", "git init -q && git add -f conf/app.yml"}})
            .is_error);
    const auto r =
        h.call(lol::tools::edit_tool(),
               json::object{{"paths", "**/*.yml"},
                            {"edits", json::array{json::object{{"old", "old"}, {"new", "new"}}}}});
    CHECK(r.is_error);
    CHECK(r.content == "no files match **/*.yml; .gitignore hides conf/app.yml: name it as path");
}

TEST_CASE("edit: a regex capture's CR and new's line break make one CRLF", "[tools][edit]") {
    // `(x\r)\n` → `$1\n` wrote `x\r\r\n`: the capture's CR, then the file's CRLF for `\n`.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x\r\ny\r\n");
    const json::object args{
        {"path", p.string()},
        {"edits",
         json::array{json::object{{"old", "(x\r)\n"}, {"new", "A$1\n"}, {"regex", true}}}}};
    const auto r = h.call(lol::tools::edit_tool(), args);
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "Ax\r\ny\r\n");
}

TEST_CASE("edit: one replacement budget holds across every edit of a file", "[tools][edit]") {
    // Each loose edit's count started at zero: replacements each under the 64 MiB a file's plan may
    // hold went past it together. An exact match takes 62 MiB, a typographic one 1.5, a whitespace
    // one 1.5: only all three together are over, so each rung must count into the one budget.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x = 1;\ny = \u2018b\u2019\n    if (c)  {\n");
    read_it(h, p);
    constexpr std::size_t kHalfMiB = 512UZ * 1024;
    json::array edits;
    for (const auto& [old, size] : {std::pair{"x = 1;", 124 * kHalfMiB},
                                    std::pair{"y = 'b'", 3 * kHalfMiB},
                                    std::pair{"if (c) {", 3 * kHalfMiB}}) {
        edits.push_back(json::object{{"old", old}, {"new", std::string(size, 'z')}});
    }
    const auto r = h.call(lol::tools::edit_tool(),
                          json::object{{"path", p.string()}, {"edits", edits}, {"dry_run", true}});
    CHECK(r.is_error);
    CHECK(has(r.content, "edit 3: more than"));
    CHECK(has(r.content, "MiB of replacement text"));
}

TEST_CASE("edit: a dash that new changes is written as new spells it", "[tools][edit]") {
    // The file's em dash, `-` in old and an en dash in new: all three fold to `-`, so the change
    // was taken for none and the em dash kept, while the call reported success.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "a \u2014 b\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "a - b", "a \u2013 b"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "a \u2013 b\n");
    // A dash new leaves as old wrote it is still the file's own.
    put(h.dir, "b.txt", "\u201chi\u201d \u2014 x\n");
    read_it(h, h.dir / "b.txt");
    const auto kept =
        h.call(lol::tools::edit_tool(), one_edit(h.dir / "b.txt", "\"hi\" - x", "\"hi\" - y"));
    CHECK_FALSE(kept.is_error);
    CHECK(slurp(h.dir, "b.txt") == "\u201chi\u201d \u2014 y\n");
}

TEST_CASE("edit: all:true on the typographic rung holds one copy of an equal replacement",
          "[tools][edit]") {
    // 40,000 em dashes to a 4 KiB text: one copy per match held 160 MiB before a byte was written.
    ToolHarness h;
    std::string text;
    for (int i = 0; i < 40'000; ++i) {
        text += "\u2014\n";
    }
    const auto p = put(h.dir, "a.txt", text);
    read_it(h, p);
    const auto before = lol::test::peak_resident_kb();
    auto args = one_edit(p, "-\n", std::string(4096, 'z') + "\n", true);
    args["dry_run"] = true;
    const auto r = h.call(lol::tools::edit_tool(), args);
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(lol::test::peak_resident_kb() - before < 64UZ * 1024);
    CHECK(slurp(h.dir, "a.txt") == text);
}

TEST_CASE("edit: XML-escaped arguments are unescaped on a miss", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.cpp", "if (a < b) {}\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "a &lt; b", "a &lt;= b"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.cpp") == "if (a <= b) {}\n");
}

TEST_CASE("edit: may_write refusal (files_owned)", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x\n");
    auto ctx = h.ctx();
    ctx.may_write = [](const std::filesystem::path&) -> std::expected<void, std::string> {
        return std::unexpected(std::string("owned by worker-2"));
    };
    const auto r = lol::test::run(h.io, lol::tools::edit_tool().run(one_edit(p, "x", "y"), ctx));
    CHECK(r.is_error);
    CHECK(has(r.content, "owned by worker-2"));
}

TEST_CASE("edit: ownership is checked where a symlink lands", "[tools][edit]") {
    ToolHarness h;
    const auto owned = put(h.dir, "theirs/a.txt", "x\n");
    std::filesystem::create_symlink(owned, h.dir / "mine.txt");
    auto ctx = h.ctx();
    ctx.may_write = [&](const std::filesystem::path& p) -> std::expected<void, std::string> {
        if (std::filesystem::weakly_canonical(p) == std::filesystem::weakly_canonical(owned)) {
            return std::unexpected(std::string("owned by worker-2"));
        }
        return {};
    };
    const auto r = lol::test::run(
        h.io, lol::tools::edit_tool().run(one_edit(h.dir / "mine.txt", "x", "y"), ctx));
    CHECK(r.is_error);
    CHECK(has(r.content, "owned by worker-2"));
    CHECK(slurp(h.dir, "theirs/a.txt") == "x\n");
}

TEST_CASE("edit: `..` in paths is the parent of what a link leads to", "[tools][edit]") {
    // By its letters `alias/..` was the root, and the files there were rewritten.
    ToolHarness h;
    std::filesystem::create_directories(h.dir / "real/sub");
    std::filesystem::create_directory_symlink("real/sub", h.dir / "alias");

    struct Case {
        std::string_view paths;
        std::string_view changed; // of a.txt, real/b.txt and real/sub/c.txt
    };

    for (const auto& c : {Case{.paths = "alias/../*.txt", .changed = "b"},
                          Case{.paths = ".//alias/./../*.txt", .changed = "b"},
                          Case{.paths = "{alias/../*.txt,none/*.txt}", .changed = "b"},
                          Case{.paths = "alias/../b.txt", .changed = "b"},
                          Case{.paths = "alias/..", .changed = "bc"},
                          Case{.paths = "alias/../sub/*.txt", .changed = "c"},
                          Case{.paths = "real/../*.txt", .changed = "a"},
                          Case{.paths = "none/../*.txt", .changed = ""}}) {
        CAPTURE(c.paths);
        put(h.dir, "a.txt", "x\n");
        put(h.dir, "real/b.txt", "x\n");
        put(h.dir, "real/sub/c.txt", "x\n");
        const auto r =
            h.call(lol::tools::edit_tool(),
                   {{"paths", c.paths}, {"edits", json::array{{{"old", "x"}, {"new", "y"}}}}});
        CAPTURE(r.content);
        CHECK(r.is_error == c.changed.empty());
        std::string changed;
        changed += slurp(h.dir, "a.txt") == "y\n" ? "a" : "";
        changed += slurp(h.dir, "real/b.txt") == "y\n" ? "b" : "";
        changed += slurp(h.dir, "real/sub/c.txt") == "y\n" ? "c" : "";
        CHECK(changed == c.changed);
    }
}

TEST_CASE("edit: parallel edits to one file serialise and both land", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "first\nsecond\n");
    boost::asio::thread_pool pool(2);
    // Each call has its own agent state (two agents) so neither trips the other's stale check.
    lol::tools::AgentState a;
    lol::tools::AgentState b;
    auto run_one =
        [&](lol::tools::AgentState& agent, const std::string& old, const std::string& replacement) {
            const lol::tools::Ctx ctx{.cwd = h.dir.path(),
                                      .repo_root = {},
                                      .scratch_dir = h.dir / "tmp",
                                      .session_id = "s",
                                      .call_id = old,
                                      .services = h.services,
                                      .agent = agent,
                                      .step = nullptr,
                                      .may_write = {}};
            return boost::asio::co_spawn(
                pool, edit_on(ctx, one_edit(p, old, replacement)), boost::asio::use_future);
        };
    auto f1 = run_one(a, "first", "FIRST");
    auto f2 = run_one(b, "second", "SECOND");
    CHECK_FALSE(f1.get().is_error);
    CHECK_FALSE(f2.get().is_error);
    pool.join();
    CHECK(slurp(h.dir, "a.txt") == "FIRST\nSECOND\n");
    CHECK(h.locks.size() == 0);
}

TEST_CASE("edit: keeps the file mode", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "run.sh", "echo a\n");
    REQUIRE(::chmod(p.c_str(), 0750) == 0);
    read_it(h, p);
    REQUIRE_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "a", "b")).is_error);
    struct stat st{};
    REQUIRE(::stat(p.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0750);
}

TEST_CASE("edit: an overlapping second match on a looser rung is ambiguous, nothing written",
          "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x \nx \nx \n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x\nx\n", "y\ny\n"));
    CHECK(r.is_error);
    CHECK(has(r.content, "overlapping places (lines 1, 2)"));
    CHECK(slurp(h.dir, "a.txt") == "x \nx \nx \n");
}

TEST_CASE("edit: a unique loose match still edits", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "x \ny \nz \n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "x\ny\n", "a\nb\n"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "a\nb\nz \n");
}

TEST_CASE("edit: the size budget counts the bytes really removed and added in a CRLF file",
          "[tools][edit]") {
    ToolHarness h;
    const std::string big(3UZ * 1024 * 1024, 'a');
    const auto p = put(h.dir, "a.txt", "head\r\n" + big + "\r\ntail\r\n");
    read_it(h, p);
    const std::string other(3UZ * 1024 * 1024, 'b');
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, big, other));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "head\r\n" + other + "\r\ntail\r\n");
}

TEST_CASE("edit: `alias/../file` edits the file the kernel names, through the symlink",
          "[tools][edit]") {
    ToolHarness h;
    std::filesystem::create_directories(h.dir / "real" / "sub");
    (void)put(h.dir, "real/file", "same text\n");
    (void)put(h.dir, "file", "same text\n"); // what a lexical `alias/..` names
    std::filesystem::create_directory_symlink(h.dir / "real" / "sub", h.dir / "alias");
    const auto via = h.dir / "alias" / ".." / "file";
    read_it(h, via);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(via, "same", "new"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "real/file") == "new text\n");
    CHECK(slurp(h.dir, "file") == "same text\n");
}

TEST_CASE("edit: every failing edit of a call is told at once", "[tools][edit]") {
    // Only the first was: three wrong edits took three more calls, each with all of them.
    ToolHarness h;
    const auto p = put(h.dir, "a.cpp", "int first(int a);\nint second(int b);\nint x;\nint x;\n");
    read_it(h, p);
    const auto r = h.call(
        lol::tools::edit_tool(),
        json::object{{"path", p.string()},
                     {"edits",
                      json::array{json::object{{"old", "int first(long a);"}, {"new", "int f();"}},
                                  json::object{{"old", "int second(int b);"}, {"new", "int s();"}},
                                  json::object{{"old", "int x;"}, {"new", "int y;"}}}}});
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(has(r.content, "2 of 3 edits failed, so none was applied"));
    CHECK(has(r.content, "edit 1: `old` not found"));
    CHECK(has(r.content, "1: int first(int a);"));
    CHECK(has(r.content, "edit 3: old matches 2 places (lines 3, 4)"));
    CHECK(slurp(h.dir, "a.cpp").starts_with("int first(int a);"));
}

TEST_CASE("edit: an old copied with its line numbers matches without them", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "def f():\n    a = 1\n\n    return a\n");
    read_it(h, p);
    auto r = h.call(
        lol::tools::edit_tool(),
        one_edit(p, "2:     a = 1\n3:\n4:     return a", "2:     a = 2\n3:\n4:     return a"));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "matched without its line numbers"));
    CHECK(slurp(h.dir, "a.py") == "def f():\n    a = 2\n\n    return a\n");
    // as grep shows a line, and a `new` without numbers
    r = h.call(lol::tools::edit_tool(), one_edit(p, "1:def f():", "def g():"));
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.py").starts_with("def g():\n"));
    // A file whose own text looks like it is matched as it is.
    const auto y = put(h.dir, "codes.yml", "200: OK\nOK\n");
    read_it(h, y);
    REQUIRE_FALSE(h.call(lol::tools::edit_tool(), one_edit(y, "200: OK", "201: OK")).is_error);
    CHECK(slurp(h.dir, "codes.yml") == "201: OK\nOK\n");
}

TEST_CASE("edit: no line number of a pasted `new` ever reaches the file", "[tools][edit]") {
    // `new` lost its numbers only when every line had one: a line added without one between them
    // wrote `1: int a = 1;` into the file, and the tool said ok.
    ToolHarness h;
    const std::string was = "int a = 1;\nint b = 2;\n";
    const auto p = put(h.dir, "a.cpp", was);
    read_it(h, p);
    const std::string old = "1: int a = 1;\n2: int b = 2;";
    auto r = h.call(lol::tools::edit_tool(),
                    one_edit(p, old, "1: int a = 1;\nint x = 3;\n2: int b = 2;"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.cpp") == "int a = 1;\nint x = 3;\nint b = 2;\n");
    // A number `old` does not have may be a number or the text: refused, the line named.
    (void)put(h.dir, "a.cpp", was);
    read_it(h, p);
    for (const std::string_view with : {"1: int a = 1;\n3: int c = 3;", // counted on
                                        "int a = 1;\n30: int c = 3;",
                                        "1: int a = 1;\n2:int b = 4;"}) { // grep's form
        r = h.call(lol::tools::edit_tool(), one_edit(p, old, with));
        INFO(with << " → " << r.content);
        CHECK(r.is_error);
        CHECK(has(r.content, "line 2 of `new`"));
        CHECK(slurp(h.dir, "a.cpp") == was);
    }
}

TEST_CASE("edit: a numbered line is unique where it is the only whole line", "[tools][edit]") {
    // The look for a second place counted the `run()` inside `rerun()`.
    ToolHarness h;
    const auto p = put(h.dir, "a.js", "run()\nrerun()\n");
    read_it(h, p);
    auto r = h.call(lol::tools::edit_tool(), one_edit(p, "1: run()", "1: stop()"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.js") == "stop()\nrerun()\n");
    // Twice at the start of a line is still twice, overlapping or not.
    (void)put(h.dir, "a.js", "a\na\na\n");
    read_it(h, p);
    r = h.call(lol::tools::edit_tool(), one_edit(p, "1: a\n2: a", "1: b"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(slurp(h.dir, "a.js") == "a\na\na\n");
}

TEST_CASE("edit: text that starts with a number of its own is kept as it is", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "codes.yml", "200: OK\n404: Not found\nGone\n");
    read_it(h, p);
    // `old` matched as it was: nothing is stripped or refused, whatever `new` looks like.
    auto r = h.call(lol::tools::edit_tool(),
                    one_edit(p, "404: Not found", "404: Missing\nx: 1\n405: No"));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "codes.yml") == "200: OK\n404: Missing\nx: 1\n405: No\nGone\n");
    // Pasted with its line number too: that one goes, the file's own stays.
    r = h.call(lol::tools::edit_tool(), one_edit(p, "1: 200: OK", "1: 201: Created"));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "codes.yml").starts_with("201: Created\n404: Missing\n"));
    // Pasted only in `old`: whose number `202` is cannot be told.
    r = h.call(lol::tools::edit_tool(), one_edit(p, "1: 201: Created", "202: Accepted"));
    CHECK(r.is_error);
    CHECK(has(r.content, "line 1 of `new`"));
    // A mistyped key is no line number: `Gone` is on line 5.
    r = h.call(lol::tools::edit_tool(), one_edit(p, "410: Gone", "410: Away"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(slurp(h.dir, "codes.yml") == "201: Created\n404: Missing\nx: 1\n405: No\nGone\n");
}

TEST_CASE("edit: an indented line pasted as grep shows it keeps its indentation", "[tools][edit]") {
    // `2:    return a` read as `N: text` is one space short: it matched inside the line, and a
    // `new` without a number went in one space too deep.
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "def f():\n    return a\n    pass\n");
    read_it(h, p);
    auto r = h.call(lol::tools::edit_tool(), one_edit(p, "2:    return a", "    return b"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.py") == "def f():\n    return b\n    pass\n");
    r = h.call(lol::tools::edit_tool(),
               one_edit(p, "2:    return b\n3:    pass", "    return c\n    pass"));
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.py") == "def f():\n    return c\n    pass\n");
}

TEST_CASE("edit: an old and new that differ only by line numbers change nothing", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "x = 1\ny = 2\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(p, "1: x = 1", "x = 1"));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(has(r.content, "nothing to change"));
}

TEST_CASE("edit: an edit that changes nothing is skipped, the others go in", "[tools][edit]") {
    // One `old` == `new` in a list refused the good edits beside it, twice in one real run; both
    // times the model then rewrote the whole file.
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "import os\nx = 1\n");
    read_it(h, p);
    json::object args{{"path", p.string()},
                      {"edits",
                       json::array{json::object{{"old", "import os"}, {"new", "import os"}},
                                   json::object{{"old", "x = 1"}, {"new", "x = 2"}}}}};
    auto r = h.call(lol::tools::edit_tool(), args);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("ok: 1 edits, +1 −1\nedit 1 changes nothing"));
    CHECK(slurp(h.dir, "a.py") == "import os\nx = 2\n");
    args["edits"] = json::array{json::object{{"old", "import os"}, {"new", "import os"}}};
    r = h.call(lol::tools::edit_tool(), args);
    CHECK(r.is_error);
    CHECK(has(r.content, "identical"));
}

TEST_CASE("edit: an error does not repeat the path the call gave", "[tools][edit]") {
    // On screen the absolute path pushed the reason out of the line.
    ToolHarness h;
    const auto p = put(h.dir, "a.py", "self.reply(200, store.get(note_id))\n");
    read_it(h, p);
    const auto r = h.call(lol::tools::edit_tool(),
                          one_edit(p, "return self.reply(200, store.get(note_id))", "pass"));
    CHECK(r.content.starts_with("edit 1: `old` not found; the closest region is lines 1-1"));
    CHECK(r.content.ends_with("1: self.reply(200, store.get(note_id))"));
}

TEST_CASE("edit paths: build output that git tracks is changed like any other file",
          "[tools][edit]") {
    // glob listed src/build/b.cpp and the rename left it out without a word.
    ToolHarness h;
    put(h.dir, "src/a.cpp", "old();\n");
    put(h.dir, "src/build/b.cpp", "old();\n");
    put(h.dir, "build/c.cpp", "old();\n"); // not tracked: a build's own
    REQUIRE_FALSE(
        h.call(lol::tools::bash_tool(), {{"command", "git init -q && git add src"}}).is_error);
    const auto r = h.call(
        lol::tools::edit_tool(),
        json::object{{"paths", "**/*.cpp"},
                     {"edits", json::array{json::object{{"old", "old()"}, {"new", "neu()"}}}}});
    INFO(r.content);
    CHECK(slurp(h.dir, "src/a.cpp") == "neu();\n");
    CHECK(slurp(h.dir, "src/build/b.cpp") == "neu();\n");
    CHECK(slurp(h.dir, "build/c.cpp") == "old();\n");
}

TEST_CASE("edit: a file that ends without a line break still does", "[tools][edit]") {
    // `old` copied with a line break the last line does not have is matched by whole lines.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "one\n  two");
    read_it(h, p);
    REQUIRE_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "  two\n", "  2\n")).is_error);
    CHECK(slurp(h.dir, "a.txt") == "one\n  2");
    REQUIRE_FALSE(h.call(lol::tools::edit_tool(), one_edit(p, "2\n", "two\n")).is_error);
    CHECK(slurp(h.dir, "a.txt") == "one\n  two");
}

TEST_CASE("edit and write: a name as long as the file system takes", "[tools][edit]") {
    // The temp file beside it had a longer one: "File name too long".
    ToolHarness h;
    const std::string name = std::string(251, 'n') + ".txt";
    REQUIRE_FALSE(
        h.call(lol::tools::write_tool(), {{"path", name}, {"content", "one\n"}}).is_error);
    const auto r = h.call(lol::tools::edit_tool(), one_edit(h.dir / name, "one", "two"));
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, name) == "two\n");
}

// ---- a file that is no UTF-8 -------------------------------------------------------------------

TEST_CASE("edit: text goes into a file that is no UTF-8 in the file's own encoding",
          "[tools][edit]") {
    // Failure first: an é went in as UTF-8 beside one of Latin-1, and the file was valid in
    // neither.
    struct Row {
        std::string was;
        std::string old;
        std::string with;
        std::string is; // empty: refused
    };

    const std::string latin = "caf\xE9 a\nchange me\n\xFC\xDF\n";
    const std::string pad(6UZ * 1024 * 1024, '.'); // edited through a mapping
    const bool big = GENERATE(false, true);
    for (const auto& row : std::vector<Row>{
             {latin, "change me", "changed \u00e9", "caf\xE9 a\nchanged \xE9\n\xFC\xDF\n"},
             {latin, "change me", "changed", "caf\xE9 a\nchanged\n\xFC\xDF\n"},
             {latin, "caf\u00e9 a", "th\u00e9", "th\xE9\nchange me\n\xFC\xDF\n"},
             {latin, "caf\u00e9 a", "cafe", "cafe\nchange me\n\xFC\xDF\n"},
             {latin, "change me", "5 \u20ac", ""},
             {latin, "change me", "\u0436", ""},
             {latin, "change me", "a\uFFFD", ""}, // as read shows its é
             // Windows-1252 has these, and the file has one of its own already.
             {"caf\xE9 \x93x\x94\nchange me\n",
              "change me",
              "5 \u20ac \u2013 \u00e9",
              "caf\xE9 \x93x\x94\n5 \x80 \x96 \xE9\n"},
             {"\xAB\xA0\xC9t\xE9\xA0\xBB\nchange me\n",
              "change me",
              "\u00e9",
              "\xAB\xA0\xC9t\xE9\xA0\xBB\n\xE9\n"},
             // Another alphabet, in Windows-1251 and in Shift-JIS: no byte of it says which.
             {"\xED\xE5\xF2\nchange me\n", "change me", "\u00e9", ""},
             {"\xEF\xF0\xE8\xE2\xE5\xF2\nchange me\n", "change me", "\u00e9", ""},
             {"\xEF\xF0\xE8\xE2\xE5\xF2\nchange me\n",
              "change me",
              "e",
              "\xEF\xF0\xE8\xE2\xE5\xF2\ne\n"},
             {"\x93\xFA\x96\x7B\x8C\xEA\nchange me\n", "change me", "\u00e9", ""},
             {"rem d\x82j\x85 vu\nchange me\n", "change me", "\u00e9", ""}, // CP850
             // UTF-8, also with a byte of it broken.
             {"caf\u00e9\nchange me\n", "change me", "\u20ac", "caf\u00e9\n\u20ac\n"},
             {"caf\u00e9 \u00fc \xFF\nchange me\n",
              "change me",
              "\u00e9",
              "caf\u00e9 \u00fc \xFF\n\u00e9\n"},
             {"plain\nchange me\n", "change me", "\u00e9", "plain\n\u00e9\n"},
         }) {
        CAPTURE(big, row.old, row.with);
        const auto tail = big ? pad + "\n" : std::string();
        for (const bool replaces : {false, true}) {
            CAPTURE(replaces);
            ToolHarness h;
            const auto p = put(h.dir, "a.txt", row.was + tail);
            auto args = one_edit(p, row.old, row.with);
            if (replaces) {
                args.erase("path");
                args["paths"] = "*.txt";
            } else if (!big) {
                read_it(h, p);
            }
            const auto r = h.call(lol::tools::edit_tool(), args);
            INFO(r.content);
            CHECK(r.is_error == row.is.empty());
            CHECK((slurp(h.dir, "a.txt") == (row.is.empty() ? row.was : row.is) + tail));
            if (row.is.empty()) {
                CHECK(has(r.content, "a.txt"));
                CHECK(has(r.content, "no UTF-8"));
            }
        }
    }
}

TEST_CASE("edit: a byte that several encodings have is Windows-1252's only where that has it",
          "[tools][edit]") {
    using lol::tools::Charset;
    const auto charset_of = [](std::string_view text) {
        lol::tools::CharsetScan scan;
        for (const char c : text) { // in pieces as small as they can be
            scan.feed({&c, 1});
        }
        return scan.result();
    };
    // Failure first: these are letters of CP850, CP437 and MacRoman, and the halves of Shift-JIS,
    // and a wrong letter went in beside them.
    for (const std::string_view other : {
             "echo \202t\202 \212 \205",      // été è à
             "rem caf\202",                   // café
             "rem d\202j\205 vu",             // déjà
             "rem voil\205 !",                // voilà
             "rem f\201r \232bung, sch\224n", // für Übung, schön
             "rem gr\224\341er",              // größer
             "rem for \206 se",               // å
             "rem \214le, ma\214tre",         // île, maître
             "rem \2345",                     // £5
             "% r\216sum\216",                // résumé
             "% l\222nea de c\227digo",       // línea, código
             "% a\226o, m\234sica",           // año, música
             "% h\232ren, \205l",             // hören, Öl
             "% B\212r",                      // Bär
             "// \203e\203X\203g",            // three katakana
             "// \223e x",
             "a \223 b",
             "\223never closed",
             "never opened\224",
             "wait\205", // … or à: no byte says which
             // The second review's, each taken for Western before.
             "label = \"100\211~\"",                     // Shift-JIS, yen
             "fmt = \"%Y\304\352%m\324\302%d\310\325\"", // GBK, year month day
             "\"5\277\351\"",                            // GBK, yuan again
             "\"100\277\370\"",                          // EUC-KR, won
             "rem Det \204r s\206 i v\206r milj\224",    // är så i vår miljö
             "rem Det \204r en milj\224",                // „r en milj”, or är en miljö
         }) {
        CAPTURE(other);
        CHECK(charset_of(other) == Charset::unknown);
    }
    for (const std::string_view it : {
             "don\222t",
             "l\222\351t\351", // l’été
             "O\222Brien \226 and the users\222 files",
             "1990\2262000",
             "5 \200, \2007/m",    // €
             "\225 one\n\225 two", // •
             "5\211 of it",        // ‰
             "\204Was?\223 (\202ja\221)",
             "\213a\233, \221so\222",
             "\223Well\205\224, c\234ur, \214uvre, Acme\231",
             // The second review's, each unknown before for the one sign that is not sure.
             "\223Well\224 \227 don\222t stop\227ever",
             "don\222t stop\227now",
             "It\222s 5 o\222clock",
             "the 1990\222s",
             "Don\222t get \222em",
             "\223He said \221no\222 to me.\224",
             "\223One.\n\n\223Two.\224",
             "It\222s C++\222s fault",
             "Han sa \224ja\224 till mig, 5 \200",
             "foto\222s van zo\222n huis, \222s avonds",
             "Le c\234ur d\222\214dipe",
             "\223a\224\227\223b\224",
             "\223Foo\224\222s",
             "It\222s fine. It\222s \223open.",
             "I\222ll go, we\222re late, I\222ve seen it",
             "L\222utilisateur a cr\351\351 l\222acc\350s", // créé, accès
         }) {
        CAPTURE(it);
        CHECK(charset_of(it) == Charset::windows1252);
    }
    for (const std::string_view it : {
             "caf\351",
             "L'\351t\351 \340 No\353l",
             "cr\351\351, \253caf\351\273, \253\300 table\273", // créé, «café», «À table»
             "s\374\337, a\347\365es",                          // süß, ações
         }) {
        CAPTURE(it);
        CHECK(charset_of(it) == Charset::latin1);
    }
    CHECK(charset_of("don\u2019t") == Charset::utf8);
    // Its mark at the start says UTF-8, whatever is broken behind it.
    CHECK(charset_of("\357\273\277caf\351 caf\351") == Charset::utf8);
    CHECK(charset_of("\357\273caf\351 caf\351") != Charset::utf8);
    lol::tools::CharsetScan scan;
    for (const std::string_view piece : {"\357", "\273\277c", "af\351 caf\351"}) {
        scan.feed(piece);
    }
    CHECK(scan.result() == Charset::utf8);
}

TEST_CASE("edit: a refusal names the character, and a success the encoding", "[tools][edit]") {
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "caf\xE9\nchange me\n");
    read_it(h, p);
    const auto refused = h.call(lol::tools::edit_tool(), one_edit(p, "change me", "5 \u20ac"));
    CHECK(has(refused.content, "edit 1: new has \u20ac, and "));
    CHECK(has(refused.content, "is no UTF-8 but Latin-1"));
    CHECK(has(refused.content, "iconv -f"));
    const auto shown = h.call(lol::tools::edit_tool(), one_edit(p, "change me", "x\uFFFD"));
    CHECK(has(shown.content, "stands for a byte of "));
    CHECK(has(h.call(lol::tools::edit_tool(), one_edit(p, "change me", "\u00e9")).content,
              "the file is Latin-1, and new went in as that"));
    const auto regex = h.call(
        lol::tools::edit_tool(),
        {{"path", p.string()},
         {"edits", json::array{{{"old", "(caf.)"}, {"new", "$1 \u00fc"}, {"regex", true}}}}});
    INFO(regex.content);
    CHECK_FALSE(regex.is_error);
    CHECK(slurp(h.dir, "a.txt") == "caf\xE9 \xFC\n\xE9\n"); // the group keeps its own bytes
}

TEST_CASE("edit: of several files the one that cannot hold the text is left out and named",
          "[tools][edit]") {
    ToolHarness h;
    put(h.dir, "a.txt", "price\n");
    put(h.dir, "b.txt", "caf\xE9 price\n");
    const auto r =
        h.call(lol::tools::edit_tool(),
               {{"paths", "*.txt"}, {"edits", json::array{{{"old", "price"}, {"new", "\u20ac"}}}}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "1 replacements in 1 files"));
    CHECK(has(r.content, "left out, 1 matches: edit 1: new has \u20ac, and "));
    CHECK(slurp(h.dir, "a.txt") == "\u20ac\n");
    CHECK(slurp(h.dir, "b.txt") == "caf\xE9 price\n");
}

TEST_CASE("edit: a file that begins with UTF-8's mark takes UTF-8", "[tools][edit]") {
    // Failure first: two broken bytes in it made it Latin-1, and the é went in as that.
    for (const bool replaces : {false, true}) {
        CAPTURE(replaces);
        ToolHarness h;
        const auto p = put(h.dir,
                           "a.txt",
                           "\xEF\xBB\xBF"
                           "change me\ncaf\xE9 caf\xE9\n");
        auto args = one_edit(p, "change me", "\u00e9");
        if (replaces) {
            args.erase("path");
            args["paths"] = "*.txt";
        } else {
            read_it(h, p);
        }
        const auto r = h.call(lol::tools::edit_tool(), args);
        INFO(r.content);
        CHECK_FALSE(r.is_error);
        CHECK(slurp(h.dir, "a.txt") == "\xEF\xBB\xBF\u00e9\ncaf\xE9 caf\xE9\n");
    }
}

TEST_CASE("edit: an old that the file's encoding cannot hold is not in the file", "[tools][edit]") {
    // Failure first: a Cyrillic а is the two bytes of `Ð°`, and took their place.
    const std::string was = "caf\xE9 caf\xE9\n\xD0\xB0 said \"so\"\n";
    for (const bool big : {false, true}) {
        for (const bool replaces : {false, true}) {
            CAPTURE(big, replaces);
            ToolHarness h;
            const auto text = was + (big ? std::string(6UZ * 1024 * 1024, '.') + "\n" : "");
            const auto p = put(h.dir, "a.txt", text);
            auto args = one_edit(p, "\u0430", "x");
            if (replaces) {
                args.erase("path");
                args["paths"] = "*.txt";
            } else if (!big) {
                read_it(h, p);
            }
            const auto r = h.call(lol::tools::edit_tool(), args);
            INFO(r.content);
            CHECK(r.is_error);
            CHECK((slurp(h.dir, "a.txt") == text));
        }
    }
    // Nor in what an earlier edit of the call writes: as that goes in, `Ð°` is those two bytes too.
    {
        ToolHarness h;
        const auto p = put(h.dir, "a.txt", was);
        read_it(h, p);
        auto args = one_edit(p, "said", "\u00d0\u00b0");
        args["edits"].as_array().push_back({{"old", "\u0430"}, {"new", "x"}});
        const auto r = h.call(lol::tools::edit_tool(), args);
        INFO(r.content);
        CHECK(r.is_error);
        CHECK((slurp(h.dir, "a.txt") == was));
    }
    // On no looser rung either, where the line has more than its quotes otherwise.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", was);
    read_it(h, p);
    const auto edit = [&h, &p](std::string_view old) {
        return h.call(lol::tools::edit_tool(), one_edit(p, old, "x"));
    };
    CHECK(edit("\u0430 said \u201cso\u201d").is_error);
    CHECK(edit("  \u0430 said \"so\"\n").is_error);
    CHECK(slurp(h.dir, "a.txt") == was);
    // Curly quotes stand for the file's own, as in any other file.
    const auto quoted = edit("said \u201cso\u201d");
    INFO(quoted.content);
    CHECK_FALSE(quoted.is_error);
    CHECK(slurp(h.dir, "a.txt") == "caf\xE9 caf\xE9\n\xD0\xB0 x\n");
}

TEST_CASE("edit: XML-unescaping writes ASCII alone, into a file of any encoding", "[tools][edit]") {
    // Only `<`, `>`, `&`, quotes and a line break are unescaped: no other character comes of it
    // behind the look at the encoding.
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "caf\xE9\n<x>\n<y>\n");
    read_it(h, p);
    for (const auto& [old, with] : {std::pair{"&lt;x&gt;", "&#233;"}, {"&lt;y&gt;", "&lt;z&gt;"}}) {
        const auto r = h.call(lol::tools::edit_tool(), one_edit(p, old, with));
        INFO(r.content);
        CHECK_FALSE(r.is_error);
    }
    CHECK(slurp(h.dir, "a.txt") == "caf\xE9\n&#233;\n<z>\n");
}

TEST_CASE("edit: a file that cannot hold a new is left out before its edits are put together",
          "[tools][edit]") {
    // Failure first: in the file that no edit goes into, two overlapped, and that ended the call.
    for (const bool big : {false, true}) {
        CAPTURE(big);
        ToolHarness h;
        const auto pad = big ? std::string(6UZ * 1024 * 1024, '.') + "\n" : std::string();
        put(h.dir, "a.txt", "price\n");
        put(h.dir, "b.txt", "caf\xE9 price\n" + pad);
        const auto r = h.call(lol::tools::edit_tool(),
                              {{"paths", "*.txt"},
                               {"edits",
                                json::array{{{"old", "price"}, {"new", "cost"}},
                                            {{"old", "caf\u00e9 price"}, {"new", "\u20ac"}}}}});
        INFO(r.content);
        CHECK_FALSE(r.is_error);
        CHECK(has(r.content, "1 replacements in 1 files"));
        CHECK(has(r.content, "left out, 2 matches: edit 2: new has \u20ac, and "));
        CHECK(slurp(h.dir, "a.txt") == "cost\n");
        CHECK((slurp(h.dir, "b.txt") == "caf\xE9 price\n" + pad));
    }
}
