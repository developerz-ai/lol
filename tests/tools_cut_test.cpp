// What a tool shortens is cut through no secret (config::first_bytes and last_bytes): the message
// is scrubbed as lol.db gets it, and then the part of a key at the edge is a key to nobody.
#include "lol/agent/ports.hpp"
#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/edit_match.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/forge/ci_logs.hpp"
#include "lol/tools/forge/threads.hpp"
#include "lol/tools/output.hpp"
#include "lol/tools/walk.hpp"

#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_web_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace lol::tools;
using lol::test::holds_cut_key;
using lol::test::keys_from;
using lol::test::kFakeKey;
namespace json = boost::json;

// A session that knows the key.
struct Rig {
    std::vector<std::string> secrets{std::string(kFakeKey)};
    lol::config::Scrubber scrubber{secrets};
    lol::test::ToolHarness h;
    Registry registry;

    Rig() {
        h.services.scrubber = [this] { return &scrubber; };
        REQUIRE(register_builtins(registry, BuiltinOptions{}));
    }

    std::string call(std::string_view name, json::object args) {
        LocalExecutor exec(registry);
        return h.call(exec, name, json::value(std::move(args))).content;
    }
};

// Where the first key starts: at one of them the edge of any cut falls into a key.
std::vector<std::size_t> offsets() {
    return {0, 4, 8, 12};
}

constexpr std::string_view kHeader = "-----BEGIN PRIVATE"
                                     " KEY-----";
constexpr std::string_view kBody =
    "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQDf/0+aBcDeFgHi";

std::string private_key(int lines = 26) {
    std::string out = std::string(kHeader) + "\n";
    for (int i = 0; i < lines; ++i) {
        out += std::string(kBody) + "\n";
    }
    return out + "-----END PRIVATE KEY-----\n";
}

std::string steps(int from, int to) {
    std::string out;
    for (int i = from; i < to; ++i) {
        out += std::format("step {} of the build is done\n", i);
    }
    return out;
}

// What is shown of it, printed in pieces of `read` bytes; the line that names the log left out.
std::string captured(const std::string& printed, const Rig& rig, std::size_t read = 5000) {
    const lol::test::TempDir dir;
    OutputCapture out(dir / "x.log");
    out.scrub_with([&rig] { return &rig.scrubber; });
    for (std::size_t at = 0; at < printed.size(); at += read) {
        out.feed(std::string_view(printed).substr(at, read));
    }
    out.finish();
    const auto shown = out.render(true);
    return shown.substr(0, shown.rfind("\nfull output: "));
}

} // namespace

TEST_CASE("cut: a result over its cap", "[tools][executor][cut]") {
    for (const auto at : offsets()) {
        CAPTURE(at);
        Rig rig;
        const auto whole = keys_from(at, 70UZ * 1024);
        REQUIRE(rig.registry.add(
            Tool{.name = "prints",
                 .description = "prints",
                 .schema = schema(R"({"type":"object","properties":{}})"),
                 .run = [&whole](const Args&, Ctx&) { return lol::agent::ready(ok(whole)); }}));
        const auto shown = rig.call("prints", {});
        CHECK(shown.contains(std::format(" of 1; saved to {}", rig.h.dir.path().string())));
        CHECK(shown.contains(kFakeKey)); // whole ones stay: the model gets its output as it is
        CHECK_FALSE(holds_cut_key(shown));
    }
}

TEST_CASE("cut: a private key in a result over its cap", "[tools][executor][cut]") {
    const auto note = [](std::size_t line, std::size_t bytes) {
        return std::format("[left out: {} from line {}]", bytes, line);
    };
    // Its body goes over the place where the end starts (kKeepTail), then over the one where the
    // head ends.
    const auto end = keep_ends(steps(0, 2000) + private_key() + steps(2000, 2250), 20'000, note);
    CHECK_FALSE(end.contains(kBody.substr(0, 8)));
    CHECK(end.contains("\nstep 2000 of the build is done\n"));
    CHECK(end.ends_with("step 2249 of the build is done\n"));
    const auto head = keep_ends(steps(0, 60) + private_key(40) + steps(60, 2000), 20'000, note);
    CHECK_FALSE(head.contains(kBody.substr(0, 8)));
    CHECK(head.contains("step 59 of the build is done\n[left out: "));
    CHECK(head.contains(" from line 61]\n"));
}

TEST_CASE("cut: a result that names the header of a private key keeps its end",
          "[tools][executor][cut]") {
    std::string found;
    for (int i = 0; i < 1200; ++i) {
        found += std::format("tests/a{}.cpp:{}:    const auto key = \"{}\";\n", i, i, kHeader);
    }
    const auto shown = keep_ends(
        found, 20'000, [](std::size_t, std::size_t) { return std::string("[left out]"); });
    CHECK(shown.starts_with("tests/a0.cpp:0:"));
    const auto tail = shown.substr(shown.find("[left out]\n") + 11);
    CHECK(tail.size() > kKeepTail - 100);
    CHECK(found.ends_with(tail));
}

TEST_CASE("cut: the arguments of a refused call", "[tools][executor][cut]") {
    for (const auto at : offsets()) {
        CAPTURE(at);
        Rig rig;
        const auto told = rig.call("write", {{"content", keys_from(at, 400)}}); // no `path`
        CHECK(told.contains("; you sent {"));
        CHECK(told.contains("…"));
        CHECK_FALSE(holds_cut_key(told));
        // Many short ones: the whole of them is cut, too.
        json::object args;
        for (int i = 0; i < 9; ++i) {
            args[std::format("a{}", i)] = keys_from(at, 80);
        }
        CHECK_FALSE(holds_cut_key(rig.call("write", args)));
    }
}

TEST_CASE("cut: a line of a command's output, however long", "[tools][output][cut]") {
    const Rig rig;
    for (const auto at : offsets()) {
        for (const std::size_t size : {6'000UZ, 200'000UZ}) { // held whole, and never held whole
            CAPTURE(at, size);
            const auto shown = captured("first\n" + keys_from(at, size) + "\nlast\n", rig);
            CHECK(shown.contains(" …[line cut]… "));
            CHECK(shown.contains(kFakeKey));
            CHECK_FALSE(holds_cut_key(shown));
        }
        // One that tells of a failure, among those left out.
        const auto failed = captured(
            steps(0, 2000) + "error: " + keys_from(at, 400) + "\n" + steps(2000, 4000), rig);
        CHECK(failed.contains("  2001: error: "));
        CHECK_FALSE(holds_cut_key(failed));
    }
}

TEST_CASE("cut: a private key in a command's output", "[tools][output][cut]") {
    const Rig rig;
    const auto shown = [&](int before, int after) {
        return captured(steps(0, before) + private_key() + steps(before, before + after), rig);
    };
    // Wherever the lines that are left out begin or end, it is there whole or not at all, and so
    // whoever scrubs the text finds it.
    std::size_t whole = 0;
    std::size_t gone = 0;
    for (int before = 0; before < 1200; before += 61) {
        for (const int after : {5, 40, 80, 120, 300, 480, 510, 3000}) {
            CAPTURE(before, after);
            const auto text = shown(before, after);
            const auto scrubbed = rig.scrubber.scrub(text);
            CHECK_FALSE(scrubbed.contains(kBody.substr(0, 8)));
            CHECK(scrubbed.contains(std::format("step {} of the build", before + after - 1)));
            const bool there = text.contains(private_key());
            CHECK(there == text.contains(kBody));
            (there ? whole : gone) += 1;
            CHECK(text.size() < kResultCapBytes);
            // Failure first: of what one read let go, what was still held counted as gone, too, and
            // a key in there took the lines before it along.
            CHECK(text == captured(steps(0, before) + private_key() + steps(before, before + after),
                                   rig,
                                   1'000'000));
        }
    }
    CHECK(whole > 0);
    CHECK(gone > 0);
}

TEST_CASE("cut: the last lines of a command", "[tools][output][cut]") {
    const Rig rig;
    const lol::test::TempDir dir;
    const auto tail = [&](const std::string& printed, std::size_t lines, std::size_t bytes) {
        OutputCapture out(dir / "x.log");
        out.scrub_with([&rig] { return &rig.scrubber; });
        out.feed(printed);
        return out.tail_text(lines, bytes);
    };
    for (const auto at : offsets()) {
        const auto shown = tail(keys_from(at, 3000), 5, 200);
        CHECK(shown.contains(kFakeKey));
        CHECK_FALSE(holds_cut_key(shown));
    }
    CHECK(tail("a\n" + private_key() + "exit now\n", 10, 4096) == "exit now");
    CHECK(tail("a\n" + private_key(), 10, 4096) == lol::config::kRedacted); // not: nothing came
    CHECK(tail("a\nb\nc\n", 2, 4096) == "b\nc");
    // The same behind so many lines that the first of the key's are let go.
    const auto many = steps(0, 3000) + private_key(200);
    CHECK(tail(many, 10, 4096) == lol::config::kRedacted);
    CHECK(tail(many + "exit now\n", 10, 4096) == "exit now");
}

TEST_CASE("cut: a command's output through bash", "[tools][bash][cut]") {
    Rig rig;
    const auto shown =
        rig.call("bash", {{"command", std::format("printf '/{}%.0s' $(seq 600)", kFakeKey)}});
    CHECK(shown.contains(" …[line cut]… "));
    CHECK_FALSE(holds_cut_key(shown));
}

TEST_CASE("cut: a long line of a file, read and searched", "[tools][read][grep][cut]") {
    const auto padding = GENERATE(0UZ, 2UZ * 1024 * 1024); // read whole, and mapped
    for (const auto at : offsets()) {
        CAPTURE(padding, at);
        Rig rig;
        lol::test::put(rig.h.dir,
                       "min.js",
                       keys_from(at, 9000) + "needle" + keys_from(at, 9000) + "\n" +
                           std::string(padding, '\n'));
        const auto page = rig.call("read", {{"path", "min.js"}, {"limit", 1}});
        CHECK(page.contains(" … [line cut at "));
        CHECK(page.contains(kFakeKey));
        CHECK_FALSE(holds_cut_key(page));

        const auto hit = rig.call("grep", {{"pattern", "needle"}, {"path", "min.js"}});
        CHECK(hit.contains(" chars cut]… "));
        CHECK(hit.contains("needle"));
        CHECK_FALSE(holds_cut_key(hit));
        const auto found = search::grep_fallback(search::GrepQuery{.pattern = "needle",
                                                                   .root = rig.h.dir / "min.js",
                                                                   .glob = {},
                                                                   .cwd = rig.h.dir.path(),
                                                                   .scratch = rig.h.dir / "tmp/lol",
                                                                   .known = &rig.scrubber});
        REQUIRE(found.has_value());
        REQUIRE(found->files.size() == 1);
        CHECK(found->files[0].lines[0].text.contains("needle"));
        CHECK_FALSE(holds_cut_key(found->files[0].lines[0].text));
    }
}

TEST_CASE("cut: a line that says why an edit missed", "[tools][edit][cut]") {
    for (const auto at : offsets()) {
        CAPTURE(at);
        Rig rig;
        const auto line = "url = " + keys_from(at, 600);
        lol::test::put(rig.h.dir, "a.toml", "[a]\n" + line + "\nport = 1\nhost = 2\n");
        (void)rig.call("read", {{"path", "a.toml"}});
        const auto edit = [&](json::array edits) {
            return rig.call("edit", {{"path", "a.toml"}, {"edits", std::move(edits)}});
        };
        const auto missed = edit({{{"old", "port = 1\nhost = 3\n"}, {"new", "port = 2\n"}}});
        INFO(missed);
        CHECK(missed.contains("2: url = "));
        CHECK_FALSE(holds_cut_key(missed));
        // An `old` that the file has in another way, and that an earlier edit writes.
        const auto twice = edit({{{"old", "[a]"}, {"new", "[a]\n  " + line + " # x"}},
                                 {{"old", "  " + line}, {"new", "url = 1"}}});
        INFO(twice);
        CHECK(twice.contains("edit 2: old is in what edit 1 writes"));
        CHECK_FALSE(holds_cut_key(twice));
    }
}

TEST_CASE("cut: a web page that is too long for one result", "[tools][web][cut]") {
    for (const auto at : offsets()) {
        CAPTURE(at);
        Rig rig;
        lol::test::ScriptedHttp http;
        rig.h.services.http = &http;
        http.on("https://a.example/x",
                lol::test::response(200,
                                    keys_from(at, 200'000) + "\n# " + keys_from(at, 400) + "\n",
                                    {{"Content-Type", "text/plain"}}));
        const auto page = rig.call("web", {{"urls", json::array{"https://a.example/x"}}});
        CHECK(page.contains("[left out: "));
        CHECK(page.contains("\n  line 2: "));
        CHECK(page.contains(kFakeKey));
        CHECK_FALSE(holds_cut_key(page));
    }
}

TEST_CASE("cut: a line of a CI log", "[tools][forge][cut]") {
    const Rig rig;
    for (const auto at : offsets()) {
        CAPTURE(at);
        const auto digest =
            forge::digest_log("error: " + keys_from(at, 900) + "\n", 5, 100, 300, &rig.scrubber);
        CHECK(digest.contains("…"));
        CHECK(digest.contains(kFakeKey));
        CHECK_FALSE(holds_cut_key(digest));
    }
}

TEST_CASE("cut: a comment on a PR that is shown in part", "[tools][forge][cut]") {
    // Only the shapes are looked for: a bot's comment has a signed link sooner than this user's
    // key.
    const std::string signature(44, 'a');
    for (std::size_t before = forge::kSaidMax - 60; before < forge::kSaidMax; before += 7) {
        CAPTURE(before);
        forge::ConversationComment comment;
        comment.author = "ci";
        comment.bot = true;
        comment.body = std::format("{}?sig={}1&x=1 log", std::string(before, '.'), signature);
        const auto shown = forge::render_conversation({comment}, false);
        const auto part = shown.find("aaaa") != std::string::npos;
        CHECK(part == shown.contains(signature + "1"));
    }
}
