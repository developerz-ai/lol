#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/fs.hpp"

#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_small_fakes.hpp"
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using lol::test::ToolHarness;

namespace {

bool has(const std::string& s, std::string_view part) {
    return s.find(part) != std::string::npos;
}

lol::tools::ToolResult write(ToolHarness& h, std::string_view path, std::string_view content) {
    return h.call(lol::tools::write_tool(), {{"path", path}, {"content", content}});
}

void git(ToolHarness& h, const std::string& args) {
    const auto r = h.call(lol::tools::bash_tool(), {{"command", "git " + args}});
    INFO(args << ": " << r.content);
    REQUIRE(r.content.starts_with("exit=0"));
}

void commit_all(ToolHarness& h) {
    git(h, "init -q");
    git(h, "add -A");
    git(h, "-c user.name=t -c user.email=t@example.com commit -qm base");
}

// The git command that a result names to get a file back, without its `git`.
std::string way_back(const std::string& said) {
    constexpr std::string_view kGit = "`git ";
    const auto from = said.find(kGit);
    REQUIRE(from != std::string::npos);
    const auto at = from + kGit.size();
    return said.substr(at, said.find('`', at) - at);
}

void read_it(ToolHarness& h, std::string_view path) {
    REQUIRE_FALSE(h.call(lol::tools::read_tool(), {{"path", path}}).is_error);
}

lol::tools::ToolResult
read_lines(ToolHarness& h, std::string_view path, std::int64_t offset, std::int64_t limit) {
    auto r =
        h.call(lol::tools::read_tool(), {{"path", path}, {"offset", offset}, {"limit", limit}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    return r;
}

// `line 1` … `line <n>`, each with `padding` behind it: over a MiB of it is read through a mapping.
std::string lines_to(int n, std::size_t padding = 0) {
    std::string out;
    for (int i = 1; i <= n; ++i) {
        out += std::format("line {}{}\n", i, std::string(padding, '.'));
    }
    return out;
}

} // namespace

TEST_CASE("write: refuses to overwrite a file it never read, and shows it", "[tools][write]") {
    // The refusal cost a read and then the whole file again: now the next call is the write.
    ToolHarness h;
    put(h.dir, "a.txt", "precious\n");
    const auto r = write(h, "a.txt", "clobber\n");
    CHECK(r.is_error);
    CHECK(has(r.content, "a.txt exists and you have not read it. Nothing was written"));
    CHECK(has(r.content, "\n1: precious"));
    CHECK(slurp(h.dir, "a.txt") == "precious\n");
    const auto again = write(h, "a.txt", "meant\n");
    CHECK_FALSE(again.is_error);
    CHECK_FALSE(has(again.content, "git"));
    CHECK(slurp(h.dir, "a.txt") == "meant\n");
}

TEST_CASE("write: a refusal that shows a part of the file does not count as a read",
          "[tools][write]") {
    // Of 5,000 lines 2,000 came with it, and the next write dropped the other 3,000.
    ToolHarness h;
    const auto big = lines_to(5000);
    put(h.dir, "a.txt", big);
    const auto r = write(h, "a.txt", "clobber\n");
    CHECK(r.is_error);
    CHECK(has(r.content, "\n2000: line 2000\n"));
    CHECK(has(r.content, "read the rest first, from offset=2001 on, or use edit.\n"));
    CHECK_FALSE(has(r.content, "counts as read"));
    CHECK(r.content.ends_with("continue with offset=2001"));
    CHECK(slurp(h.dir, "a.txt") == big);
    REQUIRE_FALSE(
        h.call(lol::tools::read_tool(), {{"path", "a.txt"}, {"offset", 2001}, {"limit", 3000}})
            .is_error);
    CHECK_FALSE(write(h, "a.txt", "meant\n").is_error);
    CHECK(slurp(h.dir, "a.txt") == "meant\n");
}

TEST_CASE("write: a file is replaced once every line of it was shown", "[tools][write][read]") {
    // Failure first: any page counted as the whole file, so ten lines read and a write lost the
    // other ninety without a word.
    ToolHarness h;
    const auto text = lines_to(100);
    put(h.dir, "a.txt", text);
    SECTION("after a part of it the refusal brings the rest") {
        read_lines(h, "a.txt", 1, 10);
        const auto r = write(h, "a.txt", "clobber\n");
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(has(r.content, "a.txt: you do not have all of it as it is now in view"));
        CHECK(has(r.content,
                  "The rest of it is below and counts as read: write again, or use edit."));
        CHECK(has(r.content, "\n11: line 11\n"));
        CHECK_FALSE(has(r.content, "\n10: line 10\n"));
        CHECK(slurp(h.dir, "a.txt") == text);
        CHECK_FALSE(write(h, "a.txt", "meant\n").is_error);
        CHECK(slurp(h.dir, "a.txt") == "meant\n");
    }
    SECTION("pages add up, in any order and with lines in common") {
        read_lines(h, "a.txt", 61, 40);
        read_lines(h, "a.txt", 1, 20);
        read_lines(h, "a.txt", 15, 46);
        CHECK_FALSE(write(h, "a.txt", "meant\n").is_error);
    }
    SECTION("a line between two pages is still missing") {
        read_lines(h, "a.txt", 1, 49);
        read_lines(h, "a.txt", 51, 50);
        const auto r = write(h, "a.txt", "clobber\n");
        CHECK(r.is_error);
        CHECK(has(r.content, "\n50: line 50\n"));
    }
    SECTION("pages of two states of the file are no read of either") {
        read_lines(h, "a.txt", 1, 50);
        put(h.dir, "a.txt", "of the user\n" + text);
        read_lines(h, "a.txt", 51, 51);
        const auto r = write(h, "a.txt", "clobber\n");
        CHECK(r.is_error);
        CHECK(has(r.content, "\n1: of the user\n"));
    }
    SECTION("the last lines alone are not all of it") {
        read_lines(h, "a.txt", -5, 5);
        CHECK(write(h, "a.txt", "clobber\n").is_error);
    }
    SECTION("a page past its end shows none of it") {
        read_lines(h, "a.txt", 500, 5);
        CHECK(write(h, "a.txt", "clobber\n").is_error);
    }
}

TEST_CASE("write: a big file read page by page is read whole", "[tools][write][read]") {
    ToolHarness h;
    put(h.dir, "big.txt", lines_to(700, 1700)); // mapped: over 1 MiB
    read_lines(h, "big.txt", 1, 20);
    CHECK(write(h, "big.txt", "clobber\n").is_error);
    CHECK(lol::test::read_to_end(h, "big.txt") > 1);
    CHECK_FALSE(write(h, "big.txt", "meant\n").is_error);
}

TEST_CASE("write: a line longer than read shows is no read of its file, and the refusal says so",
          "[tools][write][read]") {
    ToolHarness h;
    const auto text = "short\n" + std::string(100'000, 'x') + "\nend\n";
    put(h.dir, "wide.txt", text);
    read_it(h, "wide.txt");
    for (int i = 0; i < 2; ++i) {
        const auto r = write(h, "wide.txt", "clobber\n");
        CHECK(r.is_error);
        // Nobody has seen the line, and nothing has the file but the disk: no advice to delete it.
        CHECK(has(r.content,
                  "Line 2 is longer than read shows: change the file with edit, or move it to "
                  "tmp/lol/kept/ first if all of it is to go."));
        CHECK_FALSE(has(r.content, "read the rest first"));
    }
    CHECK(slurp(h.dir, "wide.txt") == text);
}

TEST_CASE("write: an edit goes on after a part was read, and makes no read of the rest",
          "[tools][write][read][edit]") {
    ToolHarness h;
    put(h.dir, "a.txt", lines_to(100));
    read_lines(h, "a.txt", 1, 10);
    const auto edit = [&](std::string_view old, std::string_view with) {
        return h.call(
            lol::tools::edit_tool(),
            {{"path", "a.txt"}, {"edits", boost::json::array{{{"old", old}, {"new", with}}}}});
    };
    const auto near = edit("line 5  \nline 6", "five\nsix"); // no exact match: a known file's
    INFO(near.content);
    CHECK_FALSE(near.is_error);
    CHECK_FALSE(edit("line 90", "ninety").is_error); // of a line that was on no page
    CHECK(write(h, "a.txt", "clobber\n").is_error);
    CHECK_FALSE(write(h, "a.txt", "meant\n").is_error); // the refusal showed all of it
}

namespace {

// As when a summary took the place of every call so far.
void summarise(ToolHarness& h) {
    std::vector<std::string> calls;
    for (int i = 1; i <= h.calls; ++i) {
        calls.push_back(std::format("call_{}", i));
    }
    h.agent.files.forget_shown(calls);
}

} // namespace

TEST_CASE("write: once what was shown is gone from the history it is shown again",
          "[tools][write][read][edit]") {
    // A summary took the place of what was read, and the write went over lines nobody had in view.
    ToolHarness h;
    put(h.dir, "read.txt", "a\nb\n");
    put(h.dir, "part.txt", "a\nb\n");
    read_it(h, "read.txt");
    read_lines(h, "part.txt", 1, 1);
    REQUIRE_FALSE(write(h, "own.txt", "a\nb\n").is_error);
    summarise(h);
    read_lines(h, "part.txt", 2, 1);
    for (const auto* name : {"read.txt", "part.txt", "own.txt"}) {
        CAPTURE(name);
        const auto r = write(h, name, "clobber\n");
        CHECK(r.is_error);
        CHECK(has(r.content, "\n1: a\n2: b"));
        CHECK(has(r.content, "Its text is below and counts as read"));
        CHECK_FALSE(write(h, name, "meant\n").is_error);
    }
    summarise(h);
    const auto edited = h.call(
        lol::tools::edit_tool(),
        {{"path", "own.txt"}, {"edits", boost::json::array{{{"old", "meant  "}, {"new", "x"}}}}});
    INFO(edited.content);
    CHECK_FALSE(edited.is_error); // still read, as far as an edit goes
}

TEST_CASE("write: a refused write goes through behind the summary that it made due itself",
          "[tools][write]") {
    // In a small window its text and the file's filled it, and each new try was refused again.
    ToolHarness h;
    put(h.dir, "a.txt", "a\nb\n");
    REQUIRE(write(h, "a.txt", "meant\n").is_error);
    summarise(h);
    SECTION("once") {
        CHECK_FALSE(write(h, "a.txt", "meant\n").is_error);
    }
    SECTION("not over what has changed since") {
        put(h.dir, "a.txt", "of the user\n");
        CHECK(write(h, "a.txt", "meant\n").is_error);
        CHECK(slurp(h.dir, "a.txt") == "of the user\n");
    }
    SECTION("not behind a second one") {
        summarise(h);
        const auto r = write(h, "a.txt", "meant\n");
        CHECK(r.is_error);
        CHECK(has(r.content, "\n1: a\n2: b"));
    }
}

TEST_CASE("write: a part read of a file git holds as it is does not hold a write up",
          "[tools][write][read]") {
    // Unread it would go through, since nothing can be lost.
    ToolHarness h;
    put(h.dir, "a.txt", lines_to(100));
    commit_all(h);
    read_lines(h, "a.txt", 1, 10);
    const auto r = write(h, "a.txt", "new\n");
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(has(r.content, "you had not read all of it: 100 lines are gone, just as git has them"));
}

TEST_CASE("write: a mark of the scrubber is never written over a key", "[tools][write]") {
    // Failure first: a history restored from lol.db has the mark where a key was, and the user's
    // key was gone once a model wrote such a text back, even one it had never read here.
    const std::string mark(GENERATE(lol::config::kRedacted, lol::config::kHeaderNamed));
    CAPTURE(mark);
    ToolHarness h;
    const auto theirs = std::format("PORT=1\nKEY={}\n", lol::test::kFakeKey);
    for (const auto* name : {"committed.env", "never.env", "read.env"}) {
        put(h.dir, name, theirs);
    }
    git(h, "init -q && git add committed.env");
    git(h, "-c user.name=t -c user.email=t@example.com commit -qm base");
    h.services.scrubber = lol::test::fake_keys; // not before: a known key is not committed
    read_it(h, "read.env");
    const auto text = std::format("PORT=2\nKEY={}\n", mark);
    for (const auto* name : {"committed.env", "never.env", "read.env"}) {
        for (int i = 0; i < 2; ++i) { // the second try fares no better
            CAPTURE(name, i);
            const auto r = write(h, name, text);
            CHECK(r.is_error);
            CHECK(has(r.content, mark));
            CHECK(has(r.content, "change the other lines with edit"));
            CHECK(has(r.content, "if the key is to go, delete the file first"));
            CHECK(slurp(h.dir, name) == theirs);
        }
    }
    // With the key in it, it is a write as any other.
    CHECK_FALSE(write(h, "read.env", "PORT=2\n" + theirs.substr(7)).is_error);

    // A source that names the header of a private key has no key, but lol.db has the mark from
    // there to the end of the text: a write from that history would lose all of it.
    const auto source =
        std::format("if (has(\"{}\")) {{\n    parse();\n}}\n", lol::test::kPemBegin);
    put(h.dir, "parse.cpp", source);
    read_it(h, "parse.cpp");
    CHECK(write(h, "parse.cpp", "if (has(\"" + mark).is_error);
    CHECK(slurp(h.dir, "parse.cpp") == source);

    // A text about the marks, in a file without a key: failure first, it was refused there.
    put(h.dir, "keys.md", "What lol does with keys.\n");
    read_it(h, "keys.md");
    CHECK_FALSE(write(h, "keys.md", "What lol writes: " + mark + "\n").is_error);
    CHECK(slurp(h.dir, "keys.md") == "What lol writes: " + mark + "\n");

    // One that has a mark, and a key as well: failure first, one more mark went over the key.
    const auto both = std::format("A={}\nB={}\n", mark, lol::test::kFakeKey);
    put(h.dir, "both.env", both);
    read_it(h, "both.env");
    const auto more = write(h, "both.env", std::format("A={0}\nB={0}\n", mark));
    CHECK(more.is_error);
    CHECK(has(more.content, "change the other lines with edit"));
    CHECK(slurp(h.dir, "both.env") == both);
    // Failure first: the file's own mark was counted for the one that stood in the key's place.
    CHECK(write(h, "both.env", std::format("B={}\n", mark)).is_error);
    CHECK(slurp(h.dir, "both.env") == both);
    // One more of them is no loss while the key is there.
    CHECK_FALSE(write(h, "both.env", std::format("C={}\n{}", mark, both)).is_error);
    CHECK_FALSE(write(h, "both.env", "PORT=1\n").is_error); // without one, what goes is meant to

    // And a new file, an empty one, and one that has them already.
    CHECK_FALSE(write(h, "new.md", text).is_error);
    put(h.dir, "empty.md", "");
    read_it(h, "empty.md");
    CHECK_FALSE(write(h, "empty.md", text).is_error);
    put(h.dir, "about.md", "What lol writes: " + mark + "\n");
    read_it(h, "about.md");
    CHECK_FALSE(write(h, "about.md", "Now: " + mark + "\n").is_error);
    CHECK(slurp(h.dir, "about.md") == "Now: " + mark + "\n");
}

TEST_CASE("write: a mark goes over no key, whatever line ends it or the file has",
          "[tools][write]") {
    // Failure first: a key of `\n` was none in a file of `\r\n`, nor the other way round.
    const std::string lf = "alpha-1111\nbravo-2222\ncharlie-3333";
    const std::string crlf = "alpha-1111\r\nbravo-2222\r\ncharlie-3333";
    const auto configured = GENERATE_COPY(lf, crlf);
    const auto written = GENERATE_COPY(lf, crlf);
    const lol::config::Scrubber known{std::vector{configured}};
    ToolHarness h;
    h.services.scrubber = [&known] { return &known; };
    const auto theirs = std::format("PORT=1\r\nKEY=\"{}\"\r\n", written);
    put(h.dir, "a.env", theirs);
    read_it(h, "a.env");
    for (const auto mark : {lol::config::kRedacted, lol::config::kHeaderNamed}) {
        const auto r = write(h, "a.env", std::format("PORT=2\nKEY=\"{}\"\n", mark));
        CAPTURE(configured, written, r.content);
        CHECK(r.is_error);
        CHECK(has(r.content, "in your text stands for a key"));
        CHECK(slurp(h.dir, "a.env") == theirs);
    }
}

TEST_CASE("write: a key that the file has twice is not lost at one place", "[tools][write]") {
    // Failure first: the one that the text kept was taken for both.
    const std::string one = "alpha-1111\nbravo-2222";
    const std::string longer = one + "\ncharlie-3333"; // the other one is a part of it
    const lol::config::Scrubber known{std::vector{one, longer}};
    ToolHarness h;
    h.services.scrubber = [&known] { return &known; };
    const auto attempt = [&](const std::string& theirs, const std::string& ours) {
        put(h.dir, "a.env", theirs);
        read_it(h, "a.env");
        const auto r = write(h, "a.env", ours);
        CAPTURE(theirs, ours, r.content);
        CHECK(slurp(h.dir, "a.env") == (r.is_error ? theirs : ours));
        CHECK(has(r.content, "change the other lines with edit") == r.is_error);
        return !r.is_error;
    };
    const auto twice = std::format("A=\"{0}\"\nB=\"{0}\"\n", one);
    CHECK_FALSE(attempt(twice, std::format("A=\"{}\"\n", one)));
    CHECK_FALSE(attempt(twice, std::format("A=\"{}\"\nB=\"\"\n", one)));
    CHECK(attempt(twice, "PORT=1\n" + twice));
    const auto both = std::format("A=\"{}\"\nB=\"{}\"\n", one, longer);
    CHECK_FALSE(attempt(both, std::format("B=\"{}\"\n", longer)));
    CHECK_FALSE(attempt(both, twice));
    CHECK(attempt(both, std::format("B=\"{}\"\nA=\"{}\"\n", longer, one))); // in any order
}

TEST_CASE("write: keys that share letters in the text are all there", "[tools][write]") {
    // Failure first: the longer one took the only place of the shorter one, and it was refused.
    const std::string mark(lol::config::kRedacted);
    const lol::config::Scrubber known{std::vector<std::string>{"abcdefghijkl", "ijklmnop"}};
    ToolHarness h;
    h.services.scrubber = [&known] { return &known; };
    put(h.dir, "a.env", "abcdefghijkl\nijklmnop\n");
    read_it(h, "a.env");
    const auto r = write(h, "a.env", mark + "\nabcdefghijklmnop\nabcdefghijkl\n");
    INFO(r.content);
    CHECK_FALSE(r.is_error);
}

TEST_CASE("write: a key that a text has twice with shared letters is there once",
          "[tools][write]") {
    // Failure first: one value held both, and the other setting lost its key to a mark.
    const lol::config::Scrubber known{std::vector<std::string>{"abc123abc"}};
    ToolHarness h;
    h.services.scrubber = [&known] { return &known; };
    const std::string theirs = "A=abc123abc\nB=abc123abc\n";
    put(h.dir, "a.env", theirs);
    read_it(h, "a.env");
    const auto r =
        write(h, "a.env", std::format("A=abc123abc123abc\nB={}\n", lol::config::kRedacted));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(slurp(h.dir, "a.env") == theirs);
}

TEST_CASE("write: many keys cost a pass over the text, not one each", "[tools][write][slow]") {
    // Failure first: the text was searched from its start for each key that the file has.
    const std::string mark(lol::config::kRedacted);
    ToolHarness h;
    h.services.scrubber = lol::test::fake_keys;
    const auto searched = [&h](const std::string& theirs, const std::string& ours, bool refused) {
        put(h.dir, "a.log", theirs);
        lol::test::read_to_end(h, "a.log"); // or the write is refused for what was not seen
        const auto before = lol::config::bytes_searched();
        const auto r = write(h, "a.log", ours);
        INFO(r.content.substr(0, 300));
        CHECK(r.is_error == refused);
        // The file and what is searched twice of it, then the text: for marks, for the first key,
        // and for all of them, with those themselves.
        CHECK(lol::config::bytes_searched() - before <
              theirs.size() + 64UZ * 1024 + 4 * (ours.size() + 1024));
    };
    const std::string plain(1024UZ * 1024, '.');
    std::string copies;
    for (int i = 0; i < 100'000; ++i) {
        copies += std::format("{}\n", lol::test::kFakeKey);
    }
    searched(copies, std::format("{}{}\n{}\n", mark, plain, lol::test::kFakeKey), true);
    searched(copies, mark + plain + copies, false);
    // As many different ones, in another order and with one of them gone.
    const auto token = [](int i) { return std::format("ghp_{:036}\n", i); }; // made up
    std::string different;
    std::string turned;
    for (int i = 0; i < 20'000; ++i) {
        different += token(i);
        turned += token(19'999 - i);
    }
    searched(different, mark + plain + turned, false);
    searched(different, mark + plain + turned.substr(41), true);
}

TEST_CASE("write: a key over several lines, in a text of other line ends and in a committed file",
          "[tools][write]") {
    const std::string key = "alpha-1111\nbravo-2222";
    const lol::config::Scrubber known{std::vector{key}};
    ToolHarness h;
    const auto theirs = std::format("a = 1\nkey = \"{}\"\n", key);
    put(h.dir, "a.env", theirs);
    put(h.dir, "read.env", theirs);
    git(h, "init -q && git add a.env");
    git(h, "-c user.name=t -c user.email=t@example.com commit -qm base");
    h.services.scrubber = [&known] { return &known; }; // not before: a known key is not committed
    // The key is there, though the model wrote its lines with the ends of another system.
    read_it(h, "read.env");
    const auto dos = write(h, "read.env", "key = \"alpha-1111\r\nbravo-2222\"\r\na = 2\r\n");
    INFO(dos.content);
    CHECK_FALSE(dos.is_error);
    // Nothing is lost where git has the file as it is, and the result says how to get it back.
    const auto kept = write(h, "a.env", "a = 2\n");
    INFO(kept.content);
    CHECK_FALSE(kept.is_error);
    CHECK_FALSE(way_back(kept.content).empty());
}

TEST_CASE("write: no more keys are held than the text has room for", "[tools][write]") {
    // A dump of tokens: the text has the first of them, and that is no reason to keep them all.
    ToolHarness h;
    std::string dump;
    for (int i = 0; dump.size() < 9UZ * 1024 * 1024; ++i) {
        dump += std::format("ghp_{:036}\n", i); // made up
    }
    put(h.dir, "a.log", dump);
    const auto before = lol::config::bytes_searched();
    const auto r = write(h, "a.log", std::format("ghp_{:036}\n{}\n", 0, lol::config::kRedacted));
    CHECK(has(r.content, "in your text stands for a key"));
    CHECK(lol::config::bytes_searched() - before < 5UZ * 1024 * 1024);
}

TEST_CASE("write: looking for a key stops at the first one", "[tools][write]") {
    ToolHarness h;
    h.services.scrubber = lol::test::fake_keys;
    const auto path = put(h.dir, "a.log", std::format("KEY={}\n", lol::test::kFakeKey));
    std::filesystem::resize_file(path, 200UZ * 1024 * 1024); // a hole behind it: no disk used
    const auto before = lol::config::bytes_searched();
    const auto r = write(h, "a.log", std::format("KEY={}\n", lol::config::kRedacted));
    CHECK(has(r.content, "in your text stands for a key"));
    CHECK(lol::config::bytes_searched() - before < 5UZ * 1024 * 1024);
}

TEST_CASE("write: a refusal that cannot show the file does not count as a read", "[tools][write]") {
    ToolHarness h;
    const std::string binary("\0\1\2\3\0\0", 6);
    put(h.dir, "a.bin", binary);
    for (int i = 0; i < 2; ++i) {
        const auto r = write(h, "a.bin", "clobber\n");
        CHECK(r.is_error);
        CHECK(has(r.content, "read it first"));
    }
    CHECK(slurp(h.dir, "a.bin") == binary);
}

TEST_CASE("write: over an unread file git does not hold as it is, it refuses", "[tools][write]") {
    // Untracked, ignored, staged only, changed, changed and staged, and changed where the index was
    // told not to look (`git status` is silent there): each would lose the user's bytes.
    ToolHarness h;
    put(h.dir, "changed.txt", "v1\n");
    put(h.dir, "staged.txt", "v1\n");
    put(h.dir, "assumed.txt", "v1\n");
    put(h.dir, ".gitignore", "ignored.txt\n");
    commit_all(h);
    for (const auto* name :
         {"untracked.txt", "ignored.txt", "new.txt", "changed.txt", "staged.txt", "assumed.txt"}) {
        put(h.dir, name, "the user's\n");
    }
    git(h, "add new.txt staged.txt && git update-index --assume-unchanged assumed.txt");
    for (const auto* name :
         {"untracked.txt", "ignored.txt", "new.txt", "changed.txt", "staged.txt", "assumed.txt"}) {
        CAPTURE(name);
        const auto r = write(h, name, "clobber\n");
        CHECK(r.is_error);
        CHECK(has(r.content, "1: the user's"));
        CHECK(slurp(h.dir, name) == "the user's\n");
    }
}

TEST_CASE("write: another agent's file stays refused, whatever git holds", "[tools][write]") {
    ToolHarness h;
    put(h.dir, "theirs.txt", "v1\n");
    commit_all(h);
    auto ctx = h.ctx();
    ctx.may_write = [](const std::filesystem::path&) -> std::expected<void, std::string> {
        return std::unexpected(std::string("owned by worker-2"));
    };
    const auto r = lol::test::run(
        h.io,
        lol::tools::write_tool().run({{"path", "theirs.txt"}, {"content", "clobbered\n"}}, ctx));
    CHECK(r.is_error);
    CHECK(has(r.content, "owned by worker-2"));
    CHECK(slurp(h.dir, "theirs.txt") == "v1\n");
}

TEST_CASE("write: an unread file that git holds as it is, is replaced and said", "[tools][write]") {
    // 14 writes in 25 runs were refused for a file that `cat` had shown; nothing could be lost.
    ToolHarness h;
    put(h.dir, ".gitattributes", "*.bat text eol=crlf\n");
    put(h.dir, "src/it's.txt", "one\ntwo\n");
    put(h.dir, "run.bat", "echo\r\n"); // git holds it with LF
    put(h.dir, "real.txt", "old\n");
    std::filesystem::create_symlink("real.txt", h.dir / "link.txt");
    commit_all(h);
    put(h.dir, "src/it's.txt", "one\ntwo\n"); // the same bytes, a stamp the index does not know

    const auto r = write(h, "src/it's.txt", "new\n");
    REQUIRE_FALSE(r.is_error);
    CHECK(slurp(h.dir, "src/it's.txt") == "new\n");
    CHECK(has(r.content, "you had not read it: 2 lines are gone, just as git has them"));
    git(h, way_back(r.content)); // as it says
    CHECK(slurp(h.dir, "src/it's.txt") == "one\ntwo\n");

    REQUIRE_FALSE(write(h, "run.bat", "echo 2\n").is_error);
    CHECK(slurp(h.dir, "run.bat") == "echo 2\r\n");
    REQUIRE_FALSE(write(h, "link.txt", "new\n").is_error);
    CHECK(slurp(h.dir, "real.txt") == "new\n");

    // Its own write is no news, and neither is a new file.
    CHECK_FALSE(has(write(h, "run.bat", "echo 3\n").content, "not read"));
    CHECK_FALSE(has(write(h, "src/new.txt", "x\n").content, "not read"));
}

TEST_CASE("write: the way back that it names takes nothing out of the index", "[tools][write]") {
    // Failure first: `git checkout HEAD -- a.txt` also puts HEAD's text over what is staged, and a
    // version that the user staged and took back in the file is nowhere else.
    ToolHarness h;
    put(h.dir, "a.txt", "v1\n");
    commit_all(h);
    put(h.dir, "a.txt", "staged\n");
    git(h, "add a.txt");
    put(h.dir, "a.txt", "v1\n");
    const auto r = write(h, "a.txt", "new\n");
    INFO(r.content);
    REQUIRE_FALSE(r.is_error); // the file is as git has it
    git(h, way_back(r.content));
    CHECK(slurp(h.dir, "a.txt") == "v1\n");
    git(h, "show :a.txt > index.txt");
    CHECK(slurp(h.dir, "index.txt") == "staged\n");
}

TEST_CASE("write: the way back of a file whose name is a pattern is of that file alone",
          "[tools][write]") {
    // To git `-- '*.txt'` is every .txt there is: an hour of work in another one was gone.
    ToolHarness h;
    const std::string name = GENERATE("*.txt", "[ab].txt", ":a.txt");
    CAPTURE(name);
    put(h.dir, name, "v1\n");
    put(h.dir, "a.txt", "v1\n");
    commit_all(h);
    put(h.dir, "a.txt", "an hour of work\n");
    const auto r = write(h, name, "new\n");
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    git(h, way_back(r.content));
    CHECK(slurp(h.dir, name) == "v1\n");
    CHECK(slurp(h.dir, "a.txt") == "an hour of work\n");
}

TEST_CASE("write: refuses a stale overwrite", "[tools][write]") {
    ToolHarness h;
    put(h.dir, "a.txt", "v1\n");
    read_it(h, "a.txt");
    put(h.dir, "a.txt", "v2 from the user\n");
    const auto r = write(h, "a.txt", "v3\n");
    CHECK(r.is_error);
    CHECK(has(r.content, "changed on disk since you read it"));
    CHECK(has(r.content, "\n1: v2 from the user"));
    CHECK(slurp(h.dir, "a.txt") == "v2 from the user\n");
}

TEST_CASE("write: refuses omission placeholders", "[tools][write]") {
    ToolHarness h;
    const auto r = write(h, "a.cpp", "int main() {\n    // ... rest of code\n}\n");
    CHECK(r.is_error);
    CHECK(has(r.content, "line 2 is an omission placeholder"));
    CHECK_FALSE(std::filesystem::exists(h.dir / "a.cpp"));
}

TEST_CASE("write: refuses pasted read prefixes", "[tools][write]") {
    ToolHarness h;
    const auto r = write(h, "a.txt", "1: one\n2: two\n3: three\n");
    CHECK(r.is_error);
    CHECK(has(r.content, "strip the line numbers"));
}

TEST_CASE("write: refuses a file's own lines with their numbers, however few", "[tools][write]") {
    // Three in a row were refused; a line added without a number broke the row, and the numbers
    // were written.
    ToolHarness h;
    REQUIRE_FALSE(write(h, "a.txt", "one\ntwo\n").is_error);
    auto r = write(h, "a.txt", "1: one\nnew\n2: two\n");
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(has(r.content, "strip the line numbers"));
    CHECK(slurp(h.dir, "a.txt") == "one\ntwo\n");
    CHECK(write(h, "a.txt", "changed\n2: two\n").is_error);
    // Numbers of its own stay: a map of codes, new or over an old one.
    REQUIRE_FALSE(write(h, "codes.yml", "1: one\nx: 0\n2: two\n").is_error);
    REQUIRE_FALSE(write(h, "codes.yml", "1: one\nx: 0\n2: two\n3: three\n").is_error);
    CHECK(slurp(h.dir, "codes.yml") == "1: one\nx: 0\n2: two\n3: three\n");
}

TEST_CASE("write: refuses .git and lockfiles", "[tools][write]") {
    ToolHarness h;
    CHECK(has(write(h, ".git/config", "x").content, ".git/"));
    CHECK(has(write(h, "yarn.lock", "x").content, "yarn install"));
}

TEST_CASE("write: a big file is written and replaced without loading the old one",
          "[tools][write]") {
    ToolHarness h;
    const std::string big(6UZ * 1024 * 1024, 'a');
    const auto first = write(h, "big.txt", big + "\r\n");
    REQUIRE_FALSE(first.is_error);
    const auto p = h.dir / "big.txt";
    CHECK(h.agent.files.check_fresh(p).has_value());
    // Replaced: freshness through the mapped hash, CRLF kept from the old file's head.
    const auto second = write(h, "big.txt", "short\nfile\n");
    REQUIRE_FALSE(second.is_error);
    CHECK(slurp(h.dir, "big.txt") == "short\r\nfile\r\n");
}

TEST_CASE("write: creates parent dirs and counts lines", "[tools][write]") {
    ToolHarness h;
    const auto r = write(h, "deep/er/new.txt", "a\nb\n");
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "wrote 2 lines"));
    CHECK(slurp(h.dir, "deep/er/new.txt") == "a\nb\n");
    // its own write counts as seen: a rewrite needs no read
    CHECK_FALSE(write(h, "deep/er/new.txt", "c\n").is_error);
    CHECK(slurp(h.dir, "deep/er/new.txt") == "c\n");
}

TEST_CASE("write: keeps mode, BOM and CRLF of the old file", "[tools][write]") {
    ToolHarness h;
    const auto p = put(h.dir,
                       "w.bat",
                       "\xEF\xBB\xBF"
                       "@echo off\r\n");
    REQUIRE(::chmod(p.c_str(), 0755) == 0);
    read_it(h, "w.bat");
    REQUIRE_FALSE(write(h, "w.bat", "@echo on\nexit\n").is_error);
    CHECK(slurp(h.dir, "w.bat") == "\xEF\xBB\xBF"
                                   "@echo on\r\nexit\r\n");
    struct stat st{};
    REQUIRE(::stat(p.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0755);
}

TEST_CASE("write: through a symlink edits the target and keeps the link", "[tools][write]") {
    ToolHarness h;
    put(h.dir, "real.txt", "old\n");
    std::filesystem::create_symlink(h.dir / "real.txt", h.dir / "link.txt");
    read_it(h, "link.txt");
    REQUIRE_FALSE(write(h, "link.txt", "new\n").is_error);
    CHECK(std::filesystem::is_symlink(h.dir / "link.txt"));
    CHECK(slurp(h.dir, "real.txt") == "new\n");
}

TEST_CASE("write: ownership is checked where a symlink lands", "[tools][write]") {
    ToolHarness h;
    const auto owned = put(h.dir, "theirs/a.txt", "x\n");
    const auto fresh = h.dir / "theirs/new.txt";
    std::filesystem::create_symlink(owned, h.dir / "mine.txt");
    std::filesystem::create_symlink(fresh, h.dir / "dangling.txt");
    read_it(h, "mine.txt");
    auto ctx = h.ctx();
    const auto theirs = std::filesystem::canonical(h.dir / "theirs");
    ctx.may_write = [&](const std::filesystem::path& p) -> std::expected<void, std::string> {
        if (p.parent_path() == theirs) {
            return std::unexpected(std::string("owned by worker-2"));
        }
        return {};
    };
    for (const auto* link : {"mine.txt", "dangling.txt"}) {
        CAPTURE(link);
        const auto r = lol::test::run(
            h.io,
            lol::tools::write_tool().run(
                {{"path", (h.dir / link).string()}, {"content", "clobbered\n"}}, ctx));
        CHECK(r.is_error);
        CHECK(has(r.content, "owned by worker-2"));
    }
    CHECK(slurp(h.dir, "theirs/a.txt") == "x\n");
    CHECK_FALSE(std::filesystem::exists(fresh));
}

TEST_CASE("write: a hard-linked file is refused, every link unchanged", "[tools][write]") {
    ToolHarness h;
    put(h.dir, "one.txt", "old\n");
    std::filesystem::create_hard_link(h.dir / "one.txt", h.dir / "two.txt");
    read_it(h, "one.txt");
    const auto r = write(h, "one.txt", "new\n");
    CHECK(r.is_error);
    CHECK(r.content.find("has 2 hard links") != std::string::npos);
    CHECK(r.content.find("cp -p") != std::string::npos);
    CHECK(slurp(h.dir, "one.txt") == "old\n");
    CHECK(slurp(h.dir, "two.txt") == "old\n");
}

TEST_CASE("write: `missing/..` in a symlink target is refused, never collapsed", "[tools][write]") {
    ToolHarness h;
    put(h.dir, "existing.txt", "keep\n");
    std::filesystem::create_symlink("missing/../existing.txt", h.dir / "link.txt");
    const auto r = write(h, "link.txt", "clobber\n");
    CHECK(r.is_error);
    CHECK(r.content.find("does not exist") != std::string::npos);
    CHECK(slurp(h.dir, "existing.txt") == "keep\n");
}

TEST_CASE("write: through a link into a missing directory creates that directory",
          "[tools][write]") {
    ToolHarness h;
    std::filesystem::create_symlink("newdir/file.txt", h.dir / "link.txt");
    const auto r = write(h, "link.txt", "made\n");
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "newdir/file.txt") == "made\n");
    CHECK(std::filesystem::is_symlink(h.dir / "link.txt"));
}

TEST_CASE("write: a scratch file at the repo root is redirected to tmp/lol", "[tools][write]") {
    ToolHarness h;
    h.repo_root = h.dir.path();
    const auto r = write(h, "debug.log", "trace\n");
    CHECK_FALSE(r.is_error);
    CHECK_FALSE(std::filesystem::exists(h.dir / "debug.log"));
    CHECK(has(r.content, "tmp/lol"));
}

TEST_CASE("write: a path asked for again is meant, and is not redirected twice", "[tools][write]") {
    // The model wrote a file the user had asked for, was redirected, wrote it again, was redirected
    // again, and then moved it with bash.
    ToolHarness h;
    h.repo_root = h.dir.path();
    const auto first = write(h, "debug.log", "trace\n");
    CHECK(has(first.content, "write it to " + (h.dir / "debug.log").string() + " again"));
    CHECK_FALSE(std::filesystem::exists(h.dir / "debug.log"));
    const auto second = write(h, "debug.log", "trace\n");
    CHECK_FALSE(second.is_error);
    CHECK(slurp(h.dir, "debug.log") == "trace\n");
    CHECK(has(second.content, "wrote 1 lines to " + (h.dir / "debug.log").string()));
}

TEST_CASE("write: a refused write does not make the next one a second request", "[tools][write]") {
    // The refusal never said that the file would go to scratch, so the repeated call asked for it
    // at the root no more than the first.
    ToolHarness h;
    h.repo_root = h.dir.path();
    CHECK(write(h, "debug.log", "a\n// ... rest of code\n").is_error);
    const auto r = write(h, "debug.log", "a\n");
    CHECK_FALSE(r.is_error);
    CHECK(has(r.content, "tmp/lol"));
    CHECK_FALSE(std::filesystem::exists(h.dir / "debug.log"));
}

TEST_CASE("write: no temp files left behind", "[tools][write]") {
    ToolHarness h;
    REQUIRE_FALSE(write(h, "a.txt", "x\n").is_error);
    for (const auto& e : std::filesystem::directory_iterator(h.dir.path())) {
        CHECK_FALSE(e.path().filename().string().starts_with(".a.txt.lol-"));
    }
}

TEST_CASE("write: a file system that fails to flush is a named error, after the file landed",
          "[tools][write]") {
    if (::geteuid() == 0) {
        SKIP("root reads every directory");
    }
    const lol::test::TempDir dir;
    const auto file = put(dir, "drop/a.txt", "old\n");
    REQUIRE(::chmod(file.parent_path().c_str(), 0300) == 0);
    lol::test::FakeSyncFs flush{.error = EIO};
    const auto w = lol::tools::write_atomic(file, "new\n", std::ref(flush));
    REQUIRE(::chmod(file.parent_path().c_str(), 0700) == 0);
    REQUIRE_FALSE(w);
    CHECK(has(w.error(), "was written, but making it durable failed"));
    CHECK(has(w.error(), "Input/output error"));
    CHECK(slurp(dir, "drop/a.txt") == "new\n");
}

TEST_CASE("write: a directory that cannot be listed still takes the file, as a success",
          "[tools][write]") {
    // The directory fsync failed (mode 0300: no read), so a write that landed was an error (FT18);
    // then its fallback reopened the new file for reading, and mode 0200 was one. Proves which
    // fallback each mode takes, on real directories; the flush itself is recorded, not waited for
    // (the real one takes seconds on a busy disk).
    if (::geteuid() == 0) {
        SKIP("root reads every directory");
    }

    struct Row {
        std::string_view name;
        std::optional<mode_t> old; // the mode of the file replaced; none: a new file
        bool every;                // no descriptor to flush through: every file system
    };

    const auto row = GENERATE(Row{.name = "new", .old = std::nullopt, .every = false},
                              Row{.name = "readable", .old = 0600, .every = false},
                              Row{.name = "write-only", .old = 0200, .every = false},
                              Row{.name = "no access", .old = 0000, .every = true});
    CAPTURE(row.name);
    const lol::test::TempDir dir;
    const auto file = dir / "drop/a.txt";
    std::filesystem::create_directories(file.parent_path());
    if (row.old) {
        put(dir, "drop/a.txt", "old\n");
        REQUIRE(::chmod(file.c_str(), *row.old) == 0);
    }
    REQUIRE(::chmod(file.parent_path().c_str(), 0300) == 0);
    lol::test::FakeSyncFs flush;
    const auto w = lol::tools::write_atomic(file, "new\n", std::ref(flush));
    REQUIRE(::chmod(file.parent_path().c_str(), 0700) == 0);
    REQUIRE(::chmod(file.c_str(), 0600) == 0);
    INFO((w ? std::string() : w.error()));
    CHECK(w.has_value());
    CHECK(slurp(dir, "drop/a.txt") == "new\n");
    struct stat st{};
    REQUIRE(::stat(file.c_str(), &st) == 0);
    CHECK(flush.flushed == std::vector<ino_t>{row.every ? 0 : st.st_ino});
}

TEST_CASE("write: a directory lol can open is synced itself, no whole file system flushed",
          "[tools][write]") {
    const lol::test::TempDir dir;
    lol::test::FakeSyncFs flush;
    REQUIRE(lol::tools::write_atomic(dir / "a.txt", "new\n", std::ref(flush)));
    CHECK(flush.flushed.empty());
}

TEST_CASE("write: the old file's group is kept in a setgid directory of another group",
          "[tools][write]") {
    // The new file took the directory's group: it was compared with the effective group, not
    // with the group the new file really got.
    std::array<gid_t, 64> groups{};
    const auto n = ::getgroups(static_cast<int>(groups.size()), groups.data());
    const auto mine = ::getegid();
    const auto* other = std::find_if(
        groups.begin(), groups.begin() + std::max(n, 0), [mine](gid_t g) { return g != mine; });
    if (n <= 0 || other == groups.begin() + n) {
        SKIP("needs a second group");
    }
    ToolHarness h;
    const auto dir = h.dir / "shared";
    std::filesystem::create_directories(dir);
    REQUIRE(::chown(dir.c_str(), static_cast<uid_t>(-1), *other) == 0);
    REQUIRE(::chmod(dir.c_str(), 02775) == 0);
    const auto file = put(h.dir, "shared/a.txt", "old\n");
    REQUIRE(::chown(file.c_str(), static_cast<uid_t>(-1), mine) == 0);
    REQUIRE(lol::tools::write_atomic(file, "new\n"));
    struct stat st{};
    REQUIRE(::stat(file.c_str(), &st) == 0);
    CHECK(st.st_gid == mine);
}

TEST_CASE("write: the old file's extended attributes are kept", "[tools][write]") {
    // FT27: owner, ACL and xattrs were lost on every rewrite (a new inode is renamed in).
    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "a\n");
    constexpr std::string_view kValue = "kept";
#if defined(__APPLE__)
    const auto set = ::setxattr(p.c_str(), "user.lol_test", kValue.data(), kValue.size(), 0, 0);
#else
    const auto set = ::setxattr(p.c_str(), "user.lol_test", kValue.data(), kValue.size(), 0);
#endif
    if (set != 0) {
        SKIP("this file system takes no user xattrs");
    }
    read_it(h, "a.txt");
    REQUIRE_FALSE(write(h, "a.txt", "b\n").is_error);
    std::array<char, 16> got{};
#if defined(__APPLE__)
    const auto n = ::getxattr(p.c_str(), "user.lol_test", got.data(), got.size(), 0, 0);
#else
    const auto n = ::getxattr(p.c_str(), "user.lol_test", got.data(), got.size());
#endif
    REQUIRE(n == static_cast<ssize_t>(kValue.size()));
    CHECK(std::string_view(got.data(), kValue.size()) == kValue);
}
