// The first hour of a new user: what goes wrong between the install and the first task, and what
// lol says about it. Each message names the next command, and the exit codes are 01's.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

ScriptedModel answers() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{report("ANSWERED")}}});
    model.judge({ScriptedModel::met()});
    return model;
}

// One lol in a repo of its own, against a provider that answers as `respond` says.
struct FirstHour {
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    explicit FirstHour(Responder respond)
        : provider(FakeProvider::start(std::move(respond)).value())
        , repo(FixtureRepo::create("calc", {.with_origin = false}).value())
        , world(provider->base_url()) {}

    Captured run(std::vector<std::string> args) {
        auto ran = world.run(repo.root(), std::move(args));
        REQUIRE(ran.has_value());
        return std::move(*ran);
    }

    [[nodiscard]] std::size_t model_calls() const {
        const auto all = provider->requests();
        return static_cast<std::size_t>(
            std::ranges::count(all, std::string{"POST"}, &HttpRequest::method));
    }
};

Responder refuses(int status, std::string type, std::string message) {
    return [=](const HttpRequest&) {
        return HttpResponse{.status = status,
                            .body = std::format(R"({{"type":"error","error":{{"type":"{}",)"
                                                R"("message":"{}"}}}})",
                                                type,
                                                message)};
    };
}

} // namespace

TEST_CASE("e2e: without a key lol names the variables and lol init", "[e2e]") {
    FirstHour first{answers().responder()};
    first.world.set("ANTHROPIC_API_KEY=");
    const auto ran = first.run({"-p", "hello"});
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.err.contains("lol: no provider configured\nfix: export OPENROUTER_API_KEY="));
    CHECK(ran.err.contains("or run: lol init"));
}

TEST_CASE("e2e: a --json run with a flag lol does not have ends on its done event", "[e2e]") {
    FirstHour first{answers().responder()};
    const auto ran = first.run({"-p", "--json", "--nope", "hello"});
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.out.starts_with(R"({"t":"done","exit":2,"report":"unknown flag --nope)"));
    CHECK(ran.err.starts_with("lol: unknown flag --nope (lol -h)\n"));
    const auto plain = first.run({"-p", "--nope", "hello"});
    INFO(show(plain));
    CHECK(plain.exit.code == 2);
    CHECK(plain.out.empty());
}

TEST_CASE("e2e: lol init without a terminal does not send the user back to lol init", "[e2e]") {
    FirstHour first{answers().responder()};
    first.world.set("ANTHROPIC_API_KEY=");
    const auto ran = first.run({"init"});
    INFO(show(ran));
    CHECK(ran.exit.code == 1);
    CHECK(ran.err.contains("\nlol: init cancelled; nothing saved\n")); // on a line of its own
    CHECK(ran.err.contains("fix: run it in a terminal; a script needs no init, only a key: export "
                           "ANTHROPIC_API_KEY="));
}

TEST_CASE("e2e: a refused key says so once and names its variable", "[e2e]") {
    FirstHour first{refuses(401, "authentication_error", "invalid x-api-key")};
    for (const auto& args : {std::vector<std::string>{"-p", "hello"}, {"models"}}) {
        const auto ran = first.run(args);
        INFO(show(ran));
        CHECK(ran.exit.code == (args.front() == "models" ? 1 : 2));
        CHECK(ran.err.contains("env.anthropic: 401 the key was refused"));
        CHECK_FALSE(ran.err.contains("env.anthropic: env.anthropic")); // the name was there twice
        CHECK(ran.err.contains(
            "fix: export ANTHROPIC_API_KEY=… (a key that works), or: lol connect"));
        CHECK_FALSE(ran.err.contains("e2e-not-a-real-key"));
    }
}

TEST_CASE("e2e: a key pasted with a line break is not blamed on the url", "[e2e]") {
    FirstHour first{answers().responder()};
    first.world.set("ANTHROPIC_API_KEY=e2e-half\ne2e-other-half");
    const auto ran = first.run({"-p", "hello"});
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.err.contains("fix: the key holds a line break"));
    CHECK_FALSE(ran.err.contains("ANTHROPIC_BASE_URL"));
    CHECK_FALSE(ran.err.contains("half"));
}

TEST_CASE("e2e: a home that cannot be written says so in every command", "[e2e]") {
    FirstHour first{answers().responder()};
    first.world.set("HOME=/dev/null/me"); // no directory for anybody, root included
    for (const auto& args : {std::vector<std::string>{"-p", "hello"}, {"models"}, {"init"}}) {
        const auto ran = first.run(args);
        INFO(show(ran));
        CHECK(ran.exit.code == 2);
        CHECK(ran.err.contains("lol: cannot create /dev/null/me/.lol"));
        CHECK(ran.err.contains("fix: HOME must be a directory you can write"));
    }
}

TEST_CASE("e2e: a web page at the url is not blamed on the key", "[e2e]") {
    FirstHour first{[](const HttpRequest&) {
        return HttpResponse{.content_type = "text/html", .body = "<!doctype html><h1>Hi</h1>"};
    }};
    const auto ran = first.run({"-p", "hello"});
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.err.contains("fix: its url must be that of an API"));
    CHECK(ran.err.contains("ANTHROPIC_BASE_URL"));
}

TEST_CASE("e2e: a server that is not running is named, not the key", "[e2e]") {
    FirstHour first{answers().responder()};
    first.world.set("ANTHROPIC_BASE_URL=http://127.0.0.1:9");
    const auto ran = first.run({"-p", "hello"});
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.err.contains("fix: start the server at http://127.0.0.1:9"));
}

TEST_CASE("e2e: a mistyped model gets the one that was meant", "[e2e]") {
    FirstHour first{answers().responder()};
    const auto ran = first.run({"-m", "cluade", "-p", "hello"});
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.err.contains(
        "no model matches \"cluade\": did you mean env.anthropic/claude-e2e-1?\nfix: lol models"));
    CHECK(first.model_calls() == 0);
}

TEST_CASE("e2e: a key without credit: what to do, and the command goes on with the run", "[e2e]") {
    auto model = answers();
    model.also_lists("glm-e2e");
    FirstHour first{[scripted = model.responder()](const HttpRequest& r) {
        const bool poor = r.method == "POST" && r.body.contains("\"model\":\"claude-e2e-1\"");
        return poor ? refuses(402, "billing_error", "Your credit balance is too low")(r)
                    : scripted(r);
    }};
    // Failure first: with --json stderr held the next command, and not a word of why.
    const bool json = GENERATE(false, true);
    std::vector<std::string> args{"-m", "env.anthropic/claude-e2e-1", "-p", "hello"};
    if (json) {
        args.emplace_back("--json");
    }
    const auto ran = first.run(args);
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.err.contains("Your credit balance is too low"));
    CHECK(ran.err.contains(std::format("fix: add credit or a working key, or try another model: "
                                       "lol -p --resume=id:1{} -m <model> (lol models)\n",
                                       json ? " --json" : "")));

    const auto again = first.run({"-p", "--resume=id:1", "-m", "glm-e2e"});
    INFO(show(again));
    CHECK(again.exit.code == 0);
    CHECK(again.out.contains("ANSWERED"));
}

TEST_CASE("e2e: CA certificates that cannot be loaded end a run at once, with what to do",
          "[e2e]") {
    FirstHour first{answers().responder()};
    first.world.set("ANTHROPIC_BASE_URL=https://127.0.0.1:9");
    first.world.set("SSL_CERT_FILE=/no/ca.pem");
    const bool in_the_run = GENERATE(false, true); // else its list of models is asked first
    CAPTURE(in_the_run);
    const auto ran = in_the_run ? first.run({"-m", "env.anthropic/claude-e2e-1", "-p", "hello"})
                                : first.run({"-p", "hello"});
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.err.contains("cannot load CA certificates from '/no/ca.pem'"));
    const std::string todo =
        "fix: correct SSL_CERT_FILE, or unset it for the system's certificates";
    const auto said = ran.err.find(todo);
    CHECK(said != std::string::npos);
    CHECK(ran.err.find(todo, said + 1) == std::string::npos); // once
    CHECK_FALSE(ran.err.contains("working key"));
    CHECK_FALSE(ran.err.contains("another model")); // they all need that CA
}

TEST_CASE("e2e: the first start says what to type, later ones do not", "[e2e]") {
    constexpr std::string_view kWelcome =
        "type what you want; /goal <what> works until it is done; / lists the commands";
    Repl repl{answers()};
    repl.start();
    CHECK(repl.shows(kWelcome));
    REQUIRE(repl.quit());
    repl.start();
    CHECK_FALSE(repl.out().contains(kWelcome));
    CHECK(repl.quit());
}

TEST_CASE("e2e: in the REPL a refusal is shown whole, with what to do", "[e2e]") {
    const auto model = answers();
    Repl repl{Responder{[scripted = model.responder()](const HttpRequest& r) {
        return r.method == "POST"
                   ? refuses(
                         402,
                         "billing_error",
                         "Your credit balance is too low to access the Anthropic API. Please go "
                         "to Plans & Billing to upgrade or purchase credits.")(r)
                   : scripted(r);
    }}};
    repl.start();
    repl.type("hello");
    CHECK(repl.shows("purchase credits.")); // the end of it used to be cut off
    CHECK(repl.shows("fix: add credit"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: in the REPL a certificate that is ruled out is not blamed on the key", "[e2e]") {
    Repl repl{answers()};
    repl.start();
    repl.type("hello");
    REQUIRE(repl.done()); // so its model is known, and the next start asks for no list
    REQUIRE(repl.quit());
    repl.world().set("ANTHROPIC_BASE_URL=https://127.0.0.1:9");
    repl.world().set("SSL_CERT_FILE=/no/ca.pem");
    repl.start({"-c"});
    repl.type("again");
    CHECK(repl.shows("cannot load CA certificates from"));
    CHECK(repl.shows("fix: put that right and start lol again"));
    CHECK_FALSE(repl.since().contains("working key"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: a mistyped command is never sent to a model", "[e2e]") {
    FirstHour first{answers().responder()};
    const auto ran = first.run({"modles"});
    INFO(show(ran));
    CHECK(ran.exit.code == 2);
    CHECK(ran.err == "lol: no command modles: did you mean lol models?\n"
                     "fix: lol models, or, when it is your prompt: lol -- modles\n");
    CHECK(first.provider->requests().empty());
}

TEST_CASE("e2e: without git lol works, and says once what it cannot do", "[e2e]") {
    FirstHour first{answers().responder()};
    first.world.set("PATH=/nonexistent");
    const auto ran = first.run({"-p", "hello"});
    INFO(show(ran));
    CHECK(ran.exit.code == 0);
    CHECK(ran.out.contains("ANSWERED"));
    CHECK(ran.err.contains("lol: git is not installed"));
    CHECK_FALSE(ran.err.contains("maintenance"));
}

TEST_CASE("e2e: the first lol on a machine sets itself up, and starts", "[e2e]") {
    FirstHour first{answers().responder()};
    first.world.set("ANTHROPIC_API_KEY=");
    const auto config = first.world.home() / ".lol" / "config.toml";
    auto lol = first.world.start(first.repo.root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    const auto answer = [&lol](std::string_view prompt, std::string_view text) {
        const bool asked = lol->wait_for_output(prompt, 30s);
        INFO(lol->out());
        REQUIRE(asked);
        REQUIRE(lol->write(text));
    };
    SECTION("called off: nothing saved, and it says how to go on") {
        answer("  > ", "\x04"); // Ctrl-D
        const auto exit = lol->wait(30s);
        INFO(lol->out());
        REQUIRE(exit.has_value());
        CHECK(exit.value_or(Exit{}).code == 1);
        CHECK(lol->out().contains("init cancelled; nothing saved"));
        CHECK_FALSE(std::filesystem::exists(config));
    }
    SECTION("answered: the prompt is there, and the next lol asks nothing") {
        answer("  > ", "7\r");
        answer("  url ", first.provider->base_url() + "\r");
        answer("  name [", "\r");
        answer("  key (", "e2e-key\r");
        answer("add another", "\r");
        answer("default model", "\r");
        const bool ready =
            lol->wait_for_output("starting lol", 30s) && lol->wait_for_output("❯", 60s, 2);
        INFO(lol->out());
        REQUIRE(ready);
        CHECK(quit(*lol).value_or(Exit{.code = -1}).code == 0);
        CHECK(std::filesystem::exists(config));
        const auto again = first.run({"-p", "hello"});
        INFO(show(again));
        CHECK(again.exit.code == 0);
    }
}
