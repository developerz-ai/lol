// What a tool shortens is cut through no secret (config::first_bytes and last_bytes): the message
// is scrubbed as lol.db gets it, and then the part of a key at the edge is a key to nobody.
#include "lol/agent/ports.hpp"
#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/edit_match.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/forge/ci_logs.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/threads.hpp"
#include "lol/tools/forge/verdict.hpp"
#include "lol/tools/output.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/web/fetch.hpp"
#include "lol/tools/web/look.hpp"

#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_forge_fakes.hpp"
#include "support/tools_web_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <filesystem>
#include <format>
#include <memory>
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

TEST_CASE("cut: a result that names the header of a private key loses no failure to it",
          "[tools][executor][cut]") {
    // Failure first: from the header to the last name of a test all was taken for a key, so the
    // result's start ended in front of it, and its end began behind.
    const auto note = [](std::size_t, std::size_t) { return std::string("[left out]"); };
    // In front of all, and near the place where the end begins.
    for (const auto& log :
         {lol::test::log_of_requests(900), steps(0, 2000) + lol::test::log_of_requests(200)}) {
        const auto shown = keep_ends(log, 20'000, note);
        const auto at = shown.find("[left out]\n");
        REQUIRE(at != std::string::npos);
        CHECK(at > kKeepHead - 100);
        CHECK(shown.size() - at > kKeepTail - 100);
        CHECK(log.starts_with(shown.substr(0, at)));
        CHECK(log.ends_with(shown.substr(at + 11)));
    }
}

TEST_CASE("cut: a shortened result says how much of the original is left out",
          "[tools][executor][cut]") {
    // Failure first: marks are shorter than what they stand for, and that counted, too.
    std::string text = steps(0, 800) + std::string(kHeader) + "\n";
    for (int i = 0; i < 400; ++i) {
        text += "=== RUN   TestParsePKCS8PrivateKey\n";
    }
    std::size_t left_out = 0;
    const auto shown = keep_ends(text, 20'000, [&left_out](std::size_t, std::size_t bytes) {
        left_out = bytes;
        return std::string("[left out]");
    });
    const auto at = shown.find("[left out]\n");
    REQUIRE(at != std::string::npos);
    const auto tail = std::string_view(shown).substr(at + 11);
    CHECK(tail.starts_with("=== RUN   " + std::string(lol::config::kRedacted) + "\n"));
    CHECK(left_out == text.size() - at -
                          (static_cast<std::size_t>(std::ranges::count(tail, '\n')) *
                           std::string_view("=== RUN   TestParsePKCS8PrivateKey\n").size()));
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

TEST_CASE("cut: a key longer than any private key in a command's output", "[tools][output][cut]") {
    // Failure first: 16 KB of what was let go were kept to know a key by, and one of 20 KB had lost
    // its start there.
    Rig rig;
    rig.secrets = {lol::test::long_key(), lol::test::pem_body(lol::test::long_key().size())};
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    for (const auto& key : rig.secrets) { // in one line, and in many
        CAPTURE(key.contains('\n'));
        const auto shown = captured(
            steps(0, 2000) + std::string(100'000, '.') + key + "\n" + steps(0, 5), rig, 4000);
        INFO(shown);
        CHECK(shown.ends_with("step 4 of the build is done"));
        CHECK_FALSE(lol::test::holds_edge_of_long_key(rig.scrubber.scrub(shown)));
    }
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

TEST_CASE("cut: a long line of a mapped file, where a token's prefix is on the edge",
          "[tools][read][cut][slow]") {
    // Only the start of the line is read from such a file, so what follows the edge is not known:
    // the letters that say what the secret is may stay, which everybody has, and not one of its
    // own.
    const auto [names, own] = GENERATE(
        table<std::string, std::string>({{"github_pat_", "11ABCDEFG0123456789_abcdefghijklmnop"},
                                         {"?X-Amz-Signature=", std::string(64, 'a')}}));
    const auto secret = names + own;
    for (std::size_t before = 2000 - secret.size() - 1; before <= 2004; ++before) {
        CAPTURE(before);
        Rig rig;
        lol::test::put(rig.h.dir,
                       "min.js",
                       std::format("{} {} {}\nnext line\n{}",
                                   std::string(before - 1, '.'),
                                   secret,
                                   std::string(3000, '.'),
                                   std::string(2UZ * 1024 * 1024, '\n')));
        const auto page = rig.call("read", {{"path", "min.js"}, {"limit", 2}});
        CHECK(page.contains(" … [line cut at "));
        CHECK(page.contains("\n2: next line\n")); // the next line, and not the rest of this one
        CHECK(page.contains(names + own.front()) == page.contains(secret));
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
        // A line of `new` behind what may be a line number.
        const auto number = edit({{{"old", "3: port = 1\n4: host = 2"},
                                   {"new", "3: port = 1\n9: x = " + keys_from(at, 600)}}});
        INFO(number);
        CHECK(number.contains("starts with what may be one more or the text: `9: x = "));
        CHECK_FALSE(holds_cut_key(number));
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
        CHECK(digest.contains(lol::config::kRedacted)); // all of it is scrubbed before it is cut
        CHECK_FALSE(digest.contains(kFakeKey));
        CHECK_FALSE(holds_cut_key(digest));
    }
}

TEST_CASE("cut: what gh and a PR say, by the keys of the session", "[tools][forge][cut]") {
    // Failure first: they knew the shapes of keys alone, and this one has none.
    for (const auto at : offsets()) {
        CAPTURE(at);
        lol::test::FakeGhRunner gh;
        Rig rig;
        rig.h.services.gh = &gh;
        gh.use(rig.h.services.scrubber);
        const auto words = keys_from(0, 900) + std::string(at, '.'); // its end is shown
        const lol::config::Said said(words, words.size(), &rig.scrubber);
        // Asked for JSON, and for text.
        gh.on({"api", "graphql"}, {.exit_code = 1, .out = {}, .err = said});
        const auto refused = rig.h.call(forge::pr_tool(), {{"pr", 12}}).content;
        INFO(refused);
        CHECK(refused.contains("exit 1: "));
        CHECK_FALSE(holds_cut_key(refused));
        gh.on({"tell"}, {.exit_code = 1, .out = {}, .err = said});
        const auto text = lol::test::run(rig.h.io, forge::run_text(gh, {"tell"}, rig.h.dir.path()));
        REQUIRE_FALSE(text.has_value());
        CHECK(text.error().why.contains("exit 1: "));
        CHECK_FALSE(holds_cut_key(text.error().why));

        // An answer that is no JSON, a new PR without its address, a commit that has landed.
        gh.reset({"api", "graphql"}, {.exit_code = 0, .out = keys_from(at, 900), .err = {}});
        const auto no_json = rig.h.call(forge::pr_tool(), {{"pr", 12}}).content;
        INFO(no_json);
        CHECK(no_json.contains("expected JSON, got: "));
        CHECK_FALSE(holds_cut_key(no_json));
        gh.on({"pr", "create"}, {.exit_code = 0, .out = keys_from(at, 900), .err = {}});
        const auto created =
            rig.h
                .call(forge::pr_write_tool(), {{"action", "create"}, {"title", "t"}, {"body", "b"}})
                .content;
        INFO(created);
        CHECK(created.contains("printed no PR url: "));
        CHECK_FALSE(holds_cut_key(created));
        gh.reset({"api", "graphql"},
                 {.exit_code = 0,
                  .out = R"({"data":{"repository":{"object":{"oid":"abc"}}}})",
                  .err = {}});
        const forge::Repo repo{.host = "github.com", .owner = "o", .name = "r"};
        const std::string sha = "abc";
        const std::string base = "main";
        const auto landed = lol::test::run(rig.h.io, forge::fetch_landed(gh, repo, sha, base));
        REQUIRE(landed.has_value());
        CHECK(landed->facts.known == &rig.scrubber); // for the title of a bot that refused it

        forge::ConversationComment comment;
        comment.author = "ana";
        comment.insider = true;
        comment.id = "c1";
        comment.body = keys_from(at, 9000);
        const auto shown = forge::render_conversation({comment}, false, &rig.scrubber);
        CHECK(shown.contains(" more bytes: all: true]"));
        CHECK_FALSE(holds_cut_key(shown));
        forge::Said review;
        review.author = "ana";
        review.body = comment.body;
        CHECK_FALSE(holds_cut_key(forge::render_said({review}, false, &rig.scrubber)));

        const auto waiting = forge::unanswered_of(std::array{comment}, "bob", &rig.scrubber);
        REQUIRE(waiting.size() == 1);
        CHECK(waiting[0].said.ends_with(" …"));
        CHECK_FALSE(holds_cut_key(waiting[0].said));
        forge::PrFacts facts;
        facts.state = "OPEN";
        facts.known = &rig.scrubber;
        facts.mergeable = "MERGEABLE";
        facts.merge_state = "CLEAN";
        forge::Check test;
        test.name = "test";
        test.state = forge::CheckState::success;
        forge::Check bot;
        bot.name = "bot";
        bot.state = forge::CheckState::refused;
        bot.title = comment.body;
        facts.checks = {test, bot};
        const auto decision =
            forge::decide(facts, lol::test::must(forge::parse_time("2026-12-14T10:05:00Z")));
        INFO(decision.reason);
        CHECK(decision.reason.contains("which did not look at the change"));
        CHECK_FALSE(holds_cut_key(decision.reason));
        facts.checks[0].annotations = {"The job was not started because of a payment: " +
                                       comment.body};
        const auto unpaid =
            forge::decide(facts, lol::test::must(forge::parse_time("2026-12-14T10:05:00Z")));
        INFO(unpaid.reason);
        CHECK(unpaid.reason.contains("names a billing/account lock: "));
        CHECK_FALSE(holds_cut_key(unpaid.reason));
    }
}

TEST_CASE("cut: what a page in the browser says", "[tools][web][look][cut]") {
    const Rig rig;
    for (const auto at : offsets()) {
        CAPTURE(at);
        const auto text = keys_from(at, 900);
        const json::array nodes{
            {{"nodeId", "1"}, {"role", {{"value", "RootWebArea"}}}, {"childIds", {"2", "3"}}},
            {{"nodeId", "2"},
             {"parentId", "1"},
             {"role", {{"value", "textbox"}}},
             {"name", {{"value", text}}},
             {"value", {{"value", "v" + text}}}},
            {{"nodeId", "3"},
             {"parentId", "1"},
             {"role", {{"value", "StaticText"}}},
             {"name", {{"value", "s" + text}}}}};
        const auto outline = web::ax_outline(nodes, 16UZ * 1024, &rig.scrubber);
        INFO(outline);
        CHECK(outline.contains("textbox \""));
        CHECK(outline.contains(" value=\"v"));
        CHECK(outline.contains("text \"s"));
        CHECK_FALSE(holds_cut_key(outline));
    }
}

TEST_CASE("cut: what a page in the browser says goes on one line without its keys",
          "[tools][web][look][cut]") {
    // Failure first: a tab or a return became a space, and nobody knew the key any more. Only for a
    // line break was it searched before.
    for (const std::string between : {"\t", "\n", "\r\n", "\r"}) {
        const auto key = "one-1111-of-it" + between + "two-2222-of-it";
        CAPTURE(key);
        const lol::config::Scrubber known{std::vector<std::string>{key}};
        const json::array nodes{{{"nodeId", "1"},
                                 {"role", {{"value", "StaticText"}}},
                                 {"name", {{"value", "bad " + key}}}}};
        CHECK(web::ax_outline(nodes, 1024, &known)
                  .contains(std::format("text \"bad {}\"", lol::config::kRedacted)));
    }
}

namespace {

// What `web` says of a page whose browser is a script that ends without a word to lol.
std::string last_words(Rig& rig, std::string_view script, bool look) {
    const auto exe =
        lol::test::put(rig.h.dir, "chromium", std::format("#!/bin/sh\n{}\nexit 1\n", script));
    std::filesystem::permissions(exe, std::filesystem::perms::owner_all);
    const lol::test::ScopedEnv env{{"PATH", rig.h.dir.path().c_str()}};
    lol::test::ScriptedHttp http;
    http.on("https://app.example/",
            lol::test::response(403, lol::test::web_fixture("blocked_cf.html")));
    rig.h.services.http = &http;
    const auto tool = web::web_tool_on(
        std::make_shared<web::FetchState>(web::FetchLimits{.browser = [exe] { return exe; }}));
    json::object args{{"urls", {"https://app.example/"}}};
    if (look) {
        args["look"] = "desktop";
    }
    auto said = rig.h.call(tool, std::move(args)).content;
    CHECK(said.contains("chrome: exited before it opened a page: "));
    return said;
}

} // namespace

TEST_CASE("cut: the last words of a browser that does not start", "[tools][web][look][cut]") {
    // Failure first: a page's look and a fetch each start one, and knew the shapes of keys alone.
    const bool look = GENERATE(true, false);
    for (const auto at : offsets()) {
        CAPTURE(look, at);
        Rig rig;
        const auto said = last_words(
            rig, std::format("echo '{}{}' >&2", keys_from(0, 900), std::string(at, '.')), look);
        INFO(said);
        CHECK_FALSE(holds_cut_key(said));
    }
}

TEST_CASE("cut: a key in the last words of a browser that comes in two reads",
          "[tools][web][look][cut]") {
    // Failure first: they were cut to what is shown after each read, so the start of the key was
    // gone before its end was there, and nothing knew the rest of it any more.
    const auto [key, before] = GENERATE(table<std::string, std::size_t>(
        {{lol::test::pem_letters(2000), 0}, {private_key(), kHeader.size() + 1}}));
    const auto more = GENERATE(0UZ, 40000UZ); // behind it: as much as is kept, and dropped
    CAPTURE(before, more);
    Rig rig;
    rig.secrets.push_back(lol::test::pem_letters(2000));
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    const auto half = before + 1300;
    const auto said = last_words(rig,
                                 std::format("printf '%s' '{}' >&2\n/bin/sleep 0.2\n"
                                             "printf '%s\\n' '{}{} bye' >&2",
                                             key.substr(0, half),
                                             key.substr(half),
                                             std::string(more, '.')),
                                 false);
    INFO(said);
    CHECK(said.contains(" bye"));
    CHECK_FALSE(lol::test::holds_part_of_pem(said));
    CHECK_FALSE(said.contains(kBody.substr(20, 12)));
}

TEST_CASE("cut: a key longer than any private key in the last words of a browser",
          "[tools][web][look][cut]") {
    // Failure first: 16 KB beside what is shown were kept to know a key by.
    Rig rig;
    rig.secrets = {lol::test::long_key()};
    rig.scrubber = lol::config::Scrubber{rig.secrets};
    const auto said = last_words(
        rig,
        std::format("printf '%s' '{}{} bye' >&2", std::string(18'000, '.'), lol::test::long_key()),
        false);
    INFO(said);
    CHECK(said.contains(" bye"));
    CHECK_FALSE(lol::test::holds_edge_of_long_key(said));
}

TEST_CASE("cut: a comment on a PR that is shown in part", "[tools][forge][cut]") {
    // The shapes are looked for whoever asks: a bot's comment may have a signed link.
    const std::string signature(44, 'a');
    for (std::size_t before = forge::kSaidMax - 60; before < forge::kSaidMax; before += 7) {
        CAPTURE(before);
        forge::ConversationComment comment;
        comment.author = "ci";
        comment.bot = true;
        comment.body = std::format("{}?sig={}1&x=1 log", std::string(before, '.'), signature);
        const auto shown = forge::render_conversation({comment}, false);
        CHECK(shown.contains("aaaa") == shown.contains(signature + "1"));
    }
}
