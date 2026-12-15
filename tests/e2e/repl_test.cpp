// The REPL through a real terminal (pty): a prompt round trip, the message queue, /exit.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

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
    REQUIRE(lol->write("/exit\r"));
    const auto exit = lol->wait(10s);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
}

TEST_CASE("e2e: Enter while the agent works queues the message for the next tool boundary",
          "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.main({
        {Call{"t0", "bash", R"({"command":"echo working; sleep 6; echo slept"})"}},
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
    // Wait until the slow bash is running, then type: the agent must not be interrupted. The
    // bash sleeps 6 s so a loaded machine still delivers the note while it runs.
    for (int i = 0; i < 100 && (*provider)->requests().empty(); ++i) {
        std::this_thread::sleep_for(100ms);
    }
    std::this_thread::sleep_for(1s);
    REQUIRE(lol->write("QUEUED-NOTE also check the readme\r"));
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
    REQUIRE(lol->write("/exit\r"));
    const auto exit = lol->wait(10s);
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
    REQUIRE(lol->write("/exit\r"));
    const auto exit = lol->wait(10s);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
}
