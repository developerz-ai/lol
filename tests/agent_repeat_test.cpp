// The same call with the same bytes is answered with one line that points at the first answer
// (agent/repeat.hpp): cheap, and never a dead end, whatever is elided or summarised meanwhile.
#include "lol/agent/compact.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/repeat.hpp"
#include "lol/tools/fs.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <map>
#include <memory_resource>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using lol::provider::Role;
using lol::provider::ToolCall;
using lol::provider::ToolResult;
namespace json = boost::json;

std::string page(char c, std::size_t size = 8'000) {
    return "1: " + std::string(size - 3, c);
}

ToolCall read(std::string id, std::string path) {
    return call(std::move(id), "read", {{"path", std::move(path)}});
}

Message results(std::vector<ToolResult> rs) {
    Message m;
    m.role = Role::tool;
    for (auto& r : rs) {
        m.parts.emplace_back(std::move(r));
    }
    return m;
}

std::size_t times(std::string_view text, std::string_view what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != text.npos; at = text.find(what, at + what.size())) {
        ++n;
    }
    return n;
}

const std::string& content(const Messages& h, std::size_t at, std::size_t part = 0) {
    return std::get<ToolResult>(h[at].parts[part]).content;
}

struct Rig {
    FakeProvider model;
    FakeTools tools;
    RecordingObserver observer;
    TempDir dir;
    std::map<std::string, std::string, std::less<>> files{{"a.cpp", page('a')},
                                                          {"b.cpp", page('b')}};

    Rig() {
        tools.add(
            "read",
            [this](const auto& c, const auto&) {
                return ok(c, files.at(std::string(c.args.at("path").as_string())));
            },
            true);
        tools.add("edit", [this](const auto& c, const auto&) {
            files.at(std::string(c.args.at("path").as_string())) = page('A');
            return ok(c, "ok: 1 edit");
        });
        tools.add("batch", [](const auto& c, const auto&) { return ok(c, "never runs"); });
    }

    Messages run() {
        model.push(say("done"));
        return run_async([&](auto ex) {
            return [](auto ex2, Rig& r) -> asio::awaitable<Messages> {
                AgentSpec spec;
                spec.models = {"main"};
                Agent agent(
                    ex2,
                    spec,
                    Services{r.model, r.tools, r.observer, r.dir.path(), r.dir.path(), nullptr});
                (void)co_await agent.run("go");
                co_return agent.history();
            }(ex, *this);
        });
    }
};

} // namespace

TEST_CASE("gist: what is another at each run of the same thing is no news", "[agent][loop]") {
    const auto same = [](std::string_view a, std::string_view b) {
        return gist(a, "toolu_01Ab") == gist(b, "functions.bash:7");
    };
    CHECK(same("exit=1 (812 ms)\nFAIL a", "exit=1 (1204 ms)\nFAIL a"));
    CHECK(same("1 failed in 0.12s", "1 failed in 1m3s"));
    CHECK(same("took 59 s", "took 1 min 2 s"));
    CHECK(same("12:31:05 GET / in 3 µs", "09:02:44.120 GET / in 41 ms"));
    CHECK(same("pid 48213, port :43211", "pid 9120, port :50001"));
    CHECK(same("leak at 0x7f3a00c0", "leak at 0x55d1e0f8a"));
    CHECK(same("ok a\nok b\nFAIL c", "FAIL c\nok b\nok a"));
    CHECK(same("full log: tmp/lol/bash/7/toolu_01Ab.log",
               "full log: tmp/lol/bash/7/" + lol::tools::safe_stem("functions.bash:7") + ".log"));

    // The number a saved file has: each call's is a file of its own, also under the same id.
    CHECK(same("saved to /r/tmp/lol/out/main-toolu_01Ab-1.txt; next",
               "saved to /r/tmp/lol/out/main-functions_bash_7-12.txt; next"));
    CHECK(same("full log: tmp/lol/bash/7/toolu_01Ab.log",
               "full log: tmp/lol/bash/7/" + lol::tools::safe_stem("functions.bash:7") + ".3.log"));
    CHECK_FALSE(same("toolu_01Ab-1 failed", "functions.bash:7-2 failed"));
    CHECK(same("tmp_path = PosixPath('/tmp/pytest-of-me/pytest-47/test_a0')",
               "tmp_path = PosixPath('/tmp/pytest-of-me/pytest-48/test_a0')"));
    CHECK(same("cd /tmp/tmp.X8sk2jQ9Zb: denied", "cd /tmp/tmp.aB3dE5fG7h: denied"));
    CHECK(same("/var/folders/zz/T/x1/a.py:12: bad", "/private/tmp/y2/a.py:12: bad"));
    CHECK(same("in file:///dev/shm/run-a/x.log", "in file:///dev/shm/run-b/x.log"));
    CHECK(same("job 5d1c0f3e-9a41-4d2b-8c77-0b1de2f3a4b5 failed",
               "job 00c1a2b3-1111-4222-8333-c4d5e6f7a8b9 failed"));
    CHECK(same("container 3f9ad01c22be exited", "container b7e4410d9c5a exited"));
    CHECK(gist("at /home/me/t/a1/x", {}, "/home/me/t/") ==
          gist("at /home/me/t/b2/x", {}, "/home/me/t/"));

    CHECK_FALSE(same("/tmp/x/a.py:12: bad", "/tmp/x/a.py:14: bad"));
    CHECK_FALSE(same("at /home/me/t/a1/x", "at /home/me/t/b2/x"));
    CHECK_FALSE(same("see ./tmp/lol/a", "see ./tmp/lol/b"));
    CHECK_FALSE(same("defaced", "effaced")); // words
    CHECK_FALSE(same("up 311", "up 312"));   // the loop has a last resort for these
    CHECK_FALSE(same("3 failed in 0.12s", "2 failed in 0.12s"));
    CHECK_FALSE(same("exit=1 (3 ms)", "exit=0 (3 ms)"));
    CHECK_FALSE(same("[ 45%] a.cpp", "[ 60%] a.cpp"));
    CHECK_FALSE(same("FAIL test_12", "FAIL test_13"));
    CHECK_FALSE(same("3 more", "3 minor"));
}

TEST_CASE("repeat: an unchanged read is answered by one line that says where it stands",
          "[agent][loop]") {
    Rig rig;
    rig.model.push(calls({read("r1", "a.cpp")}));
    rig.model.push(calls({read("r2", "b.cpp")}));
    rig.model.push(calls({read("r3", "a.cpp")}));
    const auto h = rig.run();
    CHECK(content(h, 6) == "[unchanged: the same 8000 bytes as this call brought 2 steps above, "
                           "still there: read them there]");
    CHECK(times(all_text(h), page('a')) == 1);
}

TEST_CASE("repeat: a file that changed is shown again, and so is one asked for right after a line",
          "[agent][loop]") {
    Rig rig;
    rig.model.push(calls({read("r1", "a.cpp"), read("r2", "b.cpp")}));
    rig.model.push(calls({call("e1", "edit", {{"path", "a.cpp"}})}));
    rig.model.push(calls({read("r3", "a.cpp"), read("r4", "b.cpp")}));
    rig.model.push(calls({read("r5", "b.cpp")})); // it did not find it
    const auto h = rig.run();
    CHECK(content(h, 6) == page('A'));
    CHECK(content(h, 6, 1).starts_with("[unchanged: "));
    CHECK(content(h, 8).starts_with(page('b')));
}

TEST_CASE("repeat: twice in one reply, and in a batch, it is paid once", "[agent][loop]") {
    const auto inner = [](std::string path) {
        return json::object{{"tool", "read"}, {"args", json::object{{"path", std::move(path)}}}};
    };
    Rig rig;
    rig.model.push(calls({read("r1", "a.cpp"), read("r2", "a.cpp")}));
    rig.model.push(
        calls({call("b1", "batch", {{"calls", json::array{inner("a.cpp"), inner("b.cpp")}}})}));
    rig.model.push(calls({read("r3", "b.cpp")}));
    const auto h = rig.run();
    CHECK(content(h, 2, 1) == "[unchanged: the same 8000 bytes as the same call above in this "
                              "reply]");
    CHECK(
        content(h, 4).starts_with("[1 read]\n[unchanged: the same 8000 bytes as this call brought "
                                  "1 step above"));
    CHECK(content(h, 6).starts_with("[unchanged: "));
    CHECK(times(all_text(h), page('a')) == 1);
    CHECK(times(all_text(h), page('b')) == 1);
}

TEST_CASE("repeat: a command's exit code is always its own", "[agent][loop]") {
    Rig rig;
    int runs = 0;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        return ok(c, std::format("exit=1 ({} ms)\n{}", ++runs, page('t', 4'000)));
    });
    rig.model.push(calls({call("t1", "bash", {{"command", "make test"}})}));
    rig.model.push(calls({call("e1", "edit", {{"path", "a.cpp"}})}));
    rig.model.push(calls({call("t2", "bash", {{"command", "make test"}})}));
    const auto h = rig.run();
    CHECK(content(h, 6).starts_with("exit=1 (2 ms)\n[unchanged: the same 4000 bytes as this call "
                                    "brought 2 steps above"));
}

TEST_CASE("repeat: the second of two calls is compared itself, not taken for the first",
          "[agent][loop]") {
    Rig rig;
    int runs = 0;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        const bool fails = ++runs == 3;
        return ok(c, fails ? "exit=1 (1 ms)\n" + page('f') : "exit=0 (1 ms)\n" + page('t'));
    });
    const auto test = [](std::string id) { // the same call each time
        return call(std::move(id), "bash", {{"command", "make test"}});
    };
    rig.model.push(calls({test("t1")}));
    rig.model.push(calls({test("t2"), test("t3")}));
    const auto h = rig.run();
    CHECK(content(h, 4).contains("[unchanged: "));
    CHECK(content(h, 4, 1).starts_with("exit=1 (1 ms)\n" + page('f')));
}

TEST_CASE("repeat: output that stood further down in the older one is shown whole",
          "[agent][loop]") {
    Rig rig;
    int runs = 0;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        return ok(c,
                  "exit=0 (1 ms)\n" + std::string(++runs == 1 ? "installing\n" : "") + page('t'));
    });
    rig.model.push(calls({call("t1", "bash", {{"command", "make test"}})}));
    rig.model.push(calls({call("t2", "bash", {{"command", "make test"}})}));
    CHECK(content(rig.run(), 4).starts_with("exit=0 (1 ms)\n" + page('t')));
}

TEST_CASE("repeat: output that lost its end since is shown, not called unchanged",
          "[agent][loop]") {
    Rig rig;
    int runs = 0;
    rig.tools.add("bash", [&](const auto& c, const auto&) {
        return ok(c, "exit=0 (1 ms)\n" + page('t') + (++runs == 1 ? "\n3 more tests" : ""));
    });
    const auto test = [](std::string id) {
        return call(std::move(id), "bash", {{"command", "make test"}});
    };
    SECTION("in a later step") {
        rig.model.push(calls({test("t1")}));
        rig.model.push(calls({test("t2")}));
        CHECK(content(rig.run(), 4).starts_with("exit=0 (1 ms)\n" + page('t')));
    }
    SECTION("in the same reply") {
        rig.model.push(calls({test("t1"), test("t2")}));
        CHECK(content(rig.run(), 2, 1).starts_with("exit=0 (1 ms)\n" + page('t')));
    }
}

TEST_CASE("repeat: a line stands only for what the model was shown whole", "[agent][loop]") {
    // Two results that do not fit the step beside each other are saved, both.
    Rig rig;
    rig.files["a.cpp"] = page('a', 70'000);
    rig.model.push(calls({read("r1", "a.cpp"), read("r2", "a.cpp")}));
    rig.model.push(calls({read("r3", "a.cpp")}));
    const auto h = rig.run();
    for (const auto* text : {&content(h, 2), &content(h, 2, 1), &content(h, 4)}) {
        CHECK(text->contains("output saved: "));
        CHECK_FALSE(text->contains("[unchanged: "));
    }
}

TEST_CASE("repeat: of two answers to one call, a line never brings back the other one",
          "[agent][loop][compact]") {
    Rig rig;
    rig.tools.add("bash", [n = 0](const auto& c, const auto&) mutable {
        return ok(c, "exit=0 (1 ms)\n" + page(++n == 1 ? 'x' : 'y'));
    });
    const auto test = [](std::string id) {
        return call(std::move(id), "bash", {{"command", "make test"}});
    };
    rig.model.push(calls({test("t1"), test("t2")}));
    rig.model.push(calls({test("t3")}));
    auto h = rig.run();
    CHECK(content(h, 4).starts_with("exit=0 (1 ms)\n" + page('y')));

    // Nor in a history written before that was so.
    Messages old{
        user_message("go"),
        calls({test("o1"), test("o2")}),
        results({{"o1", "exit=0 (1 ms)\n" + page('x')}, {"o2", "exit=0 (1 ms)\n" + page('y')}}),
        calls({test("o3")}),
        results({{"o3", "exit=0 (1 ms)\n" + repeat_line(8'000, 1)}})};
    pin_without_summary(old, Pins{.goal = "g"}, 200, "test");
    CHECK_FALSE(all_text(old).contains(page('x')));
    CHECK(all_text(old).contains("call it again if you need it"));
}

namespace {

// user, then `between` + 1 exchanges: the read, others, and the line that points at it.
Messages pointed(std::size_t between) {
    Messages h{user_message("go"), calls({read("r0", "a.cpp")}), results({{"r0", page('a')}})};
    for (std::size_t i = 1; i <= between; ++i) {
        h.push_back(calls({read(std::format("x{}", i), std::format("x{}.cpp", i))}));
        h.push_back(results({{std::format("x{}", i), page('x', 2'000)}}));
    }
    h.push_back(calls({read("r9", "a.cpp")}));
    h.push_back(results({{"r9", repeat_line(8'000, between + 1)}}));
    return h;
}

} // namespace

TEST_CASE("repeat: elision leaves a result that a line it keeps points at", "[agent][compact]") {
    auto old = pointed(12);
    CHECK(elide_old_tool_output(old) == 3); // of 14 results 4 are old, and one of them is needed
    CHECK(times(all_text(old), page('a')) == 1);
    // Once the line is old too, both go.
    for (int i = 0; i < 10; ++i) {
        old.push_back(calls({read(std::format("y{}", i), "y.cpp")}));
        old.push_back(results({{std::format("y{}", i), "short"}}));
    }
    (void)elide_old_tool_output(old);
    CHECK(times(all_text(old), page('a')) == 0);
    CHECK_FALSE(all_text(old).contains("still there")); // failure first: the line's stub said so

    auto early = pointed(1); // the line is no later read that supersedes the first
    early.push_back(calls({read("x9", "x1.cpp")}));
    early.push_back(results({{"x9", page('X', 2'000)}}));
    CHECK(elide_superseded_reads(early, 1, *std::pmr::get_default_resource()) > 0);
    CHECK(times(all_text(early), page('a')) == 1);
    CHECK(content(early, 4).starts_with("[superseded: "));
}

TEST_CASE("repeat: elision leaves what a result it keeps points at in its turn",
          "[agent][compact]") {
    // Found by the run's walk: the batch stays for the last line, and its own line pointed at a
    // result that was gone.
    Messages h{user_message("go"), calls({read("r0", "a.cpp")}), results({{"r0", page('a')}})};
    h.push_back(calls({call("b1", "batch", {{"calls", json::array{}}})}));
    h.push_back(
        results({{"b1", "[1 read]\n" + page('x') + "\n\n[2 read]\n" + repeat_line(8'000, 1)}}));
    for (int i = 0; i < 12; ++i) {
        h.push_back(calls({read(std::format("y{}", i), "y.cpp")}));
        h.push_back(results({{std::format("y{}", i), "short"}}));
    }
    h.push_back(calls({read("x9", "x.cpp")}));
    h.push_back(results({{"x9", repeat_line(8'000, 13)}}));
    CHECK(elide_old_tool_output(h) > 0);
    CHECK(times(all_text(h), page('x')) == 1);
    CHECK(times(all_text(h), page('a')) == 1);
}

TEST_CASE("repeat: elision leaves what a line of the same reply points at", "[agent][compact]") {
    // r1 and the batch stand in one message; the batch says that it brought the same as r1.
    Messages h{
        user_message("go"),
        calls({read("r1", "a.cpp"), call("b1", "batch", {{"calls", json::array{}}})}),
        results({{"r1", page('a')},
                 {"b1", "[1 read]\n" + page('x') + "\n\n[2 read]\n" + repeat_line(8'000, 0)}})};
    SECTION("the batch stays for a later line") {
        for (int i = 0; i < 12; ++i) {
            h.push_back(calls({read(std::format("y{}", i), "y.cpp")}));
            h.push_back(results({{std::format("y{}", i), "short"}}));
        }
        h.push_back(calls({read("x9", "x.cpp")}));
        h.push_back(results({{"x9", repeat_line(8'000, 13)}}));
        CHECK(elide_old_tool_output(h) > 0);
    }
    SECTION("a later read supersedes r1") {
        h.push_back(calls({read("r2", "a.cpp"), read("z1", "z.cpp")}));
        h.push_back(results({{"r2", page('b')}, {"z1", page('z')}}));
        h.push_back(calls({read("z2", "z.cpp")}));
        h.push_back(results({{"z2", page('Z')}}));
        CHECK(elide_superseded_reads(h, 1, *std::pmr::get_default_resource()) > 0);
    }
    CHECK(times(all_text(h), page('a')) == 1);
}

TEST_CASE("elision: the rules of a directory outlive the result they came with",
          "[agent][compact]") {
    const std::string rules =
        std::format("<lol-reminder>{}Use the pool.</lol-reminder>", kPathRules);
    Messages h{user_message("go"),
               calls({read("r0", "net/a.cpp")}),
               results({{"r0", page('a') + "\n" + rules}}),
               calls({read("r1", "net/a.cpp")}),
               results({{"r1", page('b')}})};
    SECTION("a later read supersedes it") {
        CHECK(elide_superseded_reads(h, 1, *std::pmr::get_default_resource()) > 0);
    }
    SECTION("it is old") {
        for (int i = 0; i < 12; ++i) {
            h.push_back(calls({read(std::format("y{}", i), "y.cpp")}));
            h.push_back(results({{std::format("y{}", i), "short"}}));
        }
        CHECK(elide_old_tool_output(h) > 0);
    }
    CHECK(times(all_text(h), page('a')) == 0);
    CHECK(times(all_text(h), rules) == 1);
}

TEST_CASE("elision: a tag in a file's own text hides nothing that lasts", "[agent][compact]") {
    // `grep -n kOpen compact.cpp`: a tag that nothing closes, before what lol put behind it.
    const std::string grep = "613: kOpen = \"<lol-reminder>\";\n" + page('a') + "\n";
    const std::string typed = "<lol-reminder>\u2709 from user: keep the old flag</lol-reminder>";
    const std::string rules =
        std::format("<lol-reminder>{}Use the pool.</lol-reminder>", kPathRules);
    const std::string told = "<lol-reminder>12 of 20 steps are gone</lol-reminder>";
    for (const auto& lasts : {typed, rules}) {
        Messages h{user_message("go"),
                   calls({read("r0", "compact.cpp")}),
                   results({{"r0", grep + lasts + "\n" + told}}),
                   say("ok")};
        CHECK(elide_old_tool_output(h, 1) > 0);
        CHECK(times(all_text(h), page('a')) == 0);
        CHECK(times(all_text(h), lasts) == 1);
        CHECK(times(all_text(h), told) == 0);
    }
}

TEST_CASE("repeat: a summary that takes the result away puts it where the line was",
          "[agent][compact]") {
    auto h = pointed(12);
    pin_without_summary(h, Pins{.goal = "g"}, 4'000, "test");
    CHECK(times(all_text(h), page('a')) == 1);
    CHECK(content(h, h.size() - 1) == page('a'));

    // An older line for which there is no room says so, and never points at nothing.
    auto tight = pointed(3);
    tight.push_back(say("so"));
    tight.push_back(user_message("next"));
    pin_without_summary(tight, Pins{.goal = "g"}, 200, "test");
    CHECK_FALSE(all_text(tight).contains(" above, still there"));
    CHECK(all_text(tight).contains("call it again if you need it"));
}

TEST_CASE("repeat: bytes sent over a 40-step run that rereads as a cheap model does",
          "[agent][loop]") {
    // Three files, a failing suite: every fourth step reads a file it has, every fifth runs the
    // suite again with the same outcome.
    Rig rig;
    rig.files.emplace("c.cpp", page('c', 12'000));
    rig.tools.add("bash", [n = 0](const auto& c, const auto&) mutable {
        return ok(c, std::format("exit=1 ({} ms)\n{}", ++n, page('t', 5'000)));
    });
    rig.tools.add("grep", [](const auto& c, const auto&) {
        return ok(c, std::string(c.args.at("pattern").as_string()) + ": " + std::string(900, 'g'));
    });
    const std::vector<std::string> names{"a.cpp", "b.cpp", "c.cpp"};
    for (int i = 0; i < 40; ++i) {
        const auto id = std::format("s{}", i);
        if (i < 3 || i % 4 == 0) {
            rig.model.push(calls({read(id, names[static_cast<std::size_t>(i) % 3])}));
        } else if (i % 5 == 0) {
            rig.model.push(calls({call(id, "bash", {{"command", "make test"}})}));
        } else {
            rig.model.push(calls({call(id, "grep", {{"pattern", std::format("p{}", i)}})}));
        }
    }
    (void)rig.run();
    std::size_t sent = 0;
    std::size_t before = 0; // the same requests with each line replaced by what it stands for
    for (const auto& req : rig.model.requests()) {
        for (const auto& m : req.messages) {
            sent += wire_bytes(m);
        }
        for (const auto& line : repeated_in(req.messages, 0, req.messages.size())) {
            before += line.bytes;
        }
    }
    before += sent;
    CAPTURE(before, sent);
    CHECK(sent * 100 < before * 65);
}
