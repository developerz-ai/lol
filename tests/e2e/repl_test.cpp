// The REPL through a real terminal (pty): a prompt round trip, the message queue, /exit.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"
#include <fcntl.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

using namespace lol::e2e;
using namespace std::chrono_literals;

TEST_CASE("e2e: the REPL answers a prompt and /exit quits with 0", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{"hello from the fake model\nChanged: nothing.\nVerified: nothing to "
                     "run.\nDeferred: nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2)); // the editor's own prompt: it owns the tty now
    REQUIRE(lol->write("say hello\r"));
    const bool answered = lol->wait_for_output("hello from the fake model", 30s);
    INFO(lol->out());
    CHECK(answered);
    const auto exit = quit(*lol);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
}

TEST_CASE("e2e: the REPL starts where the cursor is, and the terminal's answer never shows",
          "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};

    // lol does not wait for a slow answer, and this process can be one on a busy machine: so one
    // start of a few has to be in time, but none may show it.
    bool at_cursor = false;
    for (int i = 0; i < 5 && !at_cursor; ++i) {
        auto lol = world.start(repo->root(), {}, /*pty=*/true);
        REQUIRE(lol.has_value());
        REQUIRE(lol->wait_for_output("\x1b[6n", 60s));
        REQUIRE(lol->write("\x1b[5;1R"));
        REQUIRE(lol->wait_for_output("❯", 60s, 2));
        INFO(lol->out());
        CHECK_FALSE(lol->out().contains("^[["));
        at_cursor = lol->out().contains("\x1b[5;1H");
        CHECK(quit(*lol).has_value());
        CHECK_FALSE(lol->out().contains("\x1b[r")); // leaves the shell's cursor where lol ended
    }
    CHECK(at_cursor);
}

TEST_CASE("e2e: a cursor answer that comes too late is no input", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2));
    REQUIRE(lol->write("\x1b[5;1R/status\r"));
    const bool answered = lol->wait_for_output("idle · ", 30s);
    INFO(lol->out());
    CHECK(answered);
    CHECK_FALSE(lol->out().contains("^[["));
    CHECK_FALSE(lol->out().contains("5;1R"));
    CHECK(quit(*lol).has_value());
}

TEST_CASE("e2e: without a line editor the terminal still echoes and edits what is typed", "[e2e]") {
    for (const auto* const term : {"TERM=dumb", "TERM="}) {
        INFO(term);
        ScriptedModel model{"claude-e2e-1"};
        auto provider = FakeProvider::start(model.responder());
        REQUIRE(provider.has_value());
        auto repo = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(repo.has_value());
        LolWorld world{(*provider)->base_url()};
        world.set(term);
        auto lol = world.start(repo->root(), {}, /*pty=*/true);
        REQUIRE(lol.has_value());
        REQUIRE(lol->wait_for_output("claude-e2e-1 · ", 60s));
        REQUIRE(lol->write("\r/statuX\x7fs\r")); // an empty line is no end of input
        const bool answered = lol->wait_for_output("idle · ", 30s);
        INFO(lol->out());
        CHECK(answered);
        CHECK(lol->out().contains("/statuX"));
        CHECK_FALSE(lol->out().contains("\x1b[6n"));
        CHECK(quit(*lol).has_value());
    }
}

TEST_CASE("e2e: Enter while the agent works queues the message for the next tool boundary",
          "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({
        {Call{"t0",
              "bash",
              R"({"command":"mkfifo release; touch started; read -r go < release; echo slept"})"}},
        {Say{"saw the queued note\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
             "nothing.\nNext: nothing."}},
    });
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2)); // the editor's own prompt: it owns the tty now
    REQUIRE(lol->write("run the slow thing\r"));
    // The bash runs until the note is in the queue: no timing decides which side of the tool
    // boundary it lands on.
    REQUIRE(
        lol->read_until(30s, [&] { return std::filesystem::exists(repo->root() / "started"); }));
    REQUIRE(lol->write("QUEUED-NOTE also check the readme\r"));
    REQUIRE(lol->wait_for_output("queued", 30s));
    // Non-blocking: with no bash reading any more, the open fails instead of hanging the test.
    int gate = -1;
    for (int i = 0; i < 100 && gate < 0; ++i) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open(2)
        gate = ::open((repo->root() / "release").c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (gate < 0) {
            std::this_thread::sleep_for(100ms);
        }
    }
    INFO("the bash must still wait on its fifo:\n" << lol->out());
    REQUIRE(gate >= 0);
    CHECK(::write(gate, "go\n", 3) == 3);
    ::close(gate);
    const bool answered = lol->wait_for_output("saw the queued note", 30s);
    INFO(lol->out());
    CHECK(answered);

    // The request carrying t0's tool_result: the bash ran to the end (not cut short by the
    // note), and the same request carries the queued note.
    const auto requests = (*provider)->requests();
    const auto sent = sent_tool_result(requests, "t0");
    REQUIRE(sent.has_value());
    const auto r = sent.value_or(SentToolResult{.request = 99, .is_error = true, .text = {}});
    CHECK_FALSE(r.is_error);
    CHECK(r.text.contains("slept"));
    REQUIRE(r.request < requests.size());
    CHECK(requests[r.request].body.contains("QUEUED-NOTE also check the readme"));
    const auto exit = quit(*lol);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
}

TEST_CASE("e2e: lol \"<prompt>\" runs the prompt at once, with no keystroke", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{"answered the argv prompt\nChanged: nothing.\nVerified: nothing to "
                     "run.\nDeferred: nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {"ARGV-PROMPT say hello"}, /*pty=*/true);
    REQUIRE(lol.has_value());
    // Nothing is typed: the reply can only come from the prompt on the command line.
    const bool answered = lol->wait_for_output("answered the argv prompt", 60s);
    INFO(lol->out());
    CHECK(answered);
    bool sent = false;
    for (const auto& r : (*provider)->requests()) {
        sent = sent || r.body.contains("ARGV-PROMPT say hello");
    }
    CHECK(sent);
    REQUIRE(lol->wait_for_output("❯", 30s, 2)); // idle again, and the editor owns the tty
    const auto exit = quit(*lol);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
}

TEST_CASE("e2e: up brings back what was sent, the prompt of `lol \"<prompt>\"` too", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{report("one")}}, {Say{report("two")}}, {Say{report("three")}}});
    model.judge({ScriptedModel::met()});
    Repl repl{model};
    repl.start({"ARGV-PROMPT say hello"});
    REQUIRE(repl.done());
    repl.mark();
    repl.type("something else");
    REQUIRE(repl.done());
    repl.mark();
    repl.press("\x1b[A\x1b[A twice\r");
    REQUIRE(repl.done());
    CHECK(repl.asked_with("ARGV-PROMPT say hello twice") > 0);
    CHECK(repl.quit());
}

TEST_CASE("e2e: the REPL never shows the provider key, from argv or from a reply", "[e2e]") {
    const std::string key = "e2e-not-a-real-key"; // LolWorld's ANTHROPIC_API_KEY
    ScriptedModel model{"claude-e2e-1"};
    // The fake streams a text in two halves: this one splits inside the key.
    model.main({{Say{"Changed: nothing.\nVerified: nothing to run " + key +
                     "\nDeferred: nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {"ARGV-PROMPT " + key}, /*pty=*/true);
    REQUIRE(lol.has_value());
    const bool judged = lol->wait_for_output("judge: met", 60s);
    INFO(lol->out());
    REQUIRE(judged);
    CHECK(lol->out().contains("ARGV-PROMPT «redacted»"));
    CHECK(lol->out().contains("nothing to run «redacted»"));
    CHECK_FALSE(lol->out().contains(key));
    CHECK_FALSE(lol->out().contains(key.substr(0, 12)));
    REQUIRE(lol->wait_for_output("❯", 30s, 2));
    const auto exit = quit(*lol);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);
}

TEST_CASE("e2e: Esc while a line is still being prepared starts no turn", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{"answered anyway\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    // Preparing /held runs this first; it waits for the test.
    const auto commands = repo->root() / ".claude" / "commands";
    std::filesystem::create_directories(commands);
    std::ofstream(commands / "held.md")
        << "Say hello. !`touch started; while [ ! -e release ]; do sleep 0.05; done`\n";
    const LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2)); // the editor's own prompt: it owns the tty now
    REQUIRE(lol->write("/held\r"));
    const bool prepares =
        lol->read_until(30s, [&] { return std::filesystem::exists(repo->root() / "started"); });
    INFO(lol->out());
    REQUIRE(prepares);
    REQUIRE(lol->write("\x1b"));
    const auto log_has = [&](std::string_view text) {
        for (const auto& e : std::filesystem::directory_iterator(world.home() / ".lol" / "logs")) {
            std::ifstream in(e.path());
            if (std::string{std::istreambuf_iterator<char>(in), {}}.contains(text)) {
                return true;
            }
        }
        return false;
    };
    const bool heard = lol->read_until(10s, [&] { return log_has("repl: interrupt"); });
    std::ofstream(repo->root() / "release") << "go";
    CHECK(heard);
    CHECK(lol->read_until(30s, [&] { return log_has("repl: run ended"); }));
    REQUIRE(quit(*lol).has_value());
    CHECK_FALSE(lol->out().contains("answered anyway"));
    for (const auto& r : (*provider)->requests()) {
        CHECK(r.method == "GET"); // nothing was asked of the model
    }
}

TEST_CASE("e2e: main and an agent whose tool calls share an id are told apart", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({
        {Call{"same", "task", R"({"role":"worker","prompt":"AGENT-A say where you are"})"}},
        {Say{"all done\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: "
             "nothing."}},
    });
    model.agent(
        "AGENT-A",
        {{Call{"same", "bash", R"({"command":"echo from-the-agent; exit 4"})"}}, {Say{"here"}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    auto lol = world.start(repo->root(), {"go"}, /*pty=*/true);
    REQUIRE(lol.has_value());
    const bool done = lol->wait_for_output("judge: met", 60s);
    INFO(lol->out());
    INFO(model.misses_text());
    CHECK(done);
    // The agent's failed call is its own: no line of main's says it, and main's `task` did not
    // fail.
    CHECK_FALSE(lol->out().contains("✗ bash"));
    CHECK_FALSE(lol->out().contains("✗ task"));
    CHECK(lol->write("\x0f")); // Ctrl-O lists both
    CHECK(lol->wait_for_output("✗ bash echo from-the-agent; exit 4 (exit 4)", 30s));
    CHECK(lol->wait_for_output("✓ task worker", 30s));
    REQUIRE(quit(*lol).has_value());
}
