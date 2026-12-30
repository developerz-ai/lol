// How a headless run ends: what it did, and what to run next, for a script and for a person who
// is at another window by then.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";
constexpr const char* kTwo =
    R"({"questions":[{"q":"Pay for a plan?","options":["no","yes"]},{"q":"Page style?","options":["match","bold"]}]})";

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;
};

Rig rig(ScriptedModel model, Responder responder = {}) {
    auto provider = FakeProvider::start(responder ? std::move(responder) : model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    return Rig{.model = std::move(model),
               .provider = std::move(*provider),
               .repo = std::move(*repo),
               .world = LolWorld{url}};
}

Rig asking() {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "ask", kTwo}}});
    return rig(std::move(model));
}

// The rest of the first line of `text` that starts with `head`.
std::string line_after(std::string_view text, std::string_view head) {
    const auto at = text.find(head);
    REQUIRE(at != std::string_view::npos);
    const auto from = at + head.size();
    return std::string{text.substr(from, text.find('\n', from) - from)};
}

// `command` as lol printed it, run in a shell as a person or a script would, `answers` filled in.
Captured as_printed(const Rig& r, std::string command, std::string_view answers) {
    constexpr std::string_view kPlace = "<answers>";
    if (const auto at = command.find(kPlace); at != std::string::npos) {
        command.replace(at, kPlace.size(), answers);
    }
    const auto ran =
        run_capture({"/bin/sh", "-c", R"(lol() { "$0" "$@"; }; )" + command, lol_binary().string()},
                    r.repo.root(),
                    r.world.env());
    REQUIRE(ran.has_value());
    return *ran;
}

// The event of type `t` that came last in a --json stream.
boost::json::object last(std::string_view stream, std::string_view t) {
    const auto at = stream.rfind(std::format(R"({{"t":"{}")", t));
    REQUIRE(at != std::string_view::npos);
    return boost::json::parse(stream.substr(at, stream.find('\n', at) - at)).as_object();
}

} // namespace

TEST_CASE("e2e: a run that stops to ask tells a script what to run next, with its caps", "[e2e]") {
    const auto r = asking();
    const auto plain =
        r.world.run(r.repo.root(), {"-p", "--max-turns", "40", "--width", "3", "a bigger goal"});
    REQUIRE(plain.has_value());
    INFO(show(*plain));
    CHECK(plain->exit.code == 4);
    CHECK(plain->err.contains(
        "next: lol -p --resume=id:1 --max-turns 40 --width 3 -- '<answers>'\n"));
    CHECK(plain->out.contains(
        "lol -p --resume=id:1 --max-turns 40 --width 3 -- '<answers>'")); // no other one

    const auto s = asking();
    const auto json = s.world.run(s.repo.root(), {"-p", "--json", "--max-turns", "40", "a goal"});
    REQUIRE(json.has_value());
    INFO(show(*json));
    CHECK(json->exit.code == 4);
    constexpr std::string_view kNext = "lol -p --resume=id:1 --json --max-turns 40 -- '<answers>'";
    CHECK(last(json->out, "ask").at("continue").as_string() == kNext);
    CHECK(last(json->out, "done").at("continue").as_string() == kNext);
    CHECK(json->err.contains(std::format("next: {}\n", kNext)));
}

TEST_CASE("e2e: the printed command goes on with its own run, not with a later one", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "ask", kTwo}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(model);
    const auto asked = r.world.run(r.repo.root(), {"-p", "GOAL-ALPHA"});
    REQUIRE(asked.has_value());
    INFO(show(*asked));
    REQUIRE(asked->exit.code == 4);
    const auto next = line_after(asked->err, "next: ");
    REQUIRE(next.starts_with("lol "));

    model.main({{Say{report("BETA IS IN")}}});
    const auto later = r.world.run(r.repo.root(), {"-p", "GOAL-BETA"});
    REQUIRE(later.has_value());
    REQUIRE(later->exit.code == 0);

    model.main({{Call{"t0", "ask", kTwo}}, {Say{report("ALPHA IS IN")}}});
    const auto before = r.provider->requests().size();
    const auto on = as_printed(r, next, "THE-ANSWER");
    INFO(show(on));
    CHECK(on.exit.code == 0);
    const auto requests = r.provider->requests();
    std::string sent;
    for (std::size_t i = before; i < requests.size(); ++i) {
        sent += requests[i].body;
    }
    CHECK(sent.contains("THE-ANSWER"));
    CHECK(sent.contains("GOAL-ALPHA"));
    CHECK_FALSE(sent.contains("GOAL-BETA"));
}

TEST_CASE("e2e: a run the judge gave no verdict on says how to have it proven", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("BUILT")}}});
    model.judge({"no verdict in here"});
    const auto r = rig(model);
    const auto ran = r.world.run(r.repo.root(), {"-p", "--json", "--max-turns", "40", "GOAL"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 1);
    constexpr std::string_view kNext = "lol -p --resume=id:1 --json --max-turns 40 'prove it'";
    const auto done = last(ran->out, "done");
    REQUIRE(done.contains("continue"));
    CHECK(done.at("continue").as_string() == kNext);
    CHECK(ran->err.contains(std::format("next: {}\n", kNext)));

    model.main({{Say{report("BUILT")}}, {Say{report("PROVEN")}}});
    model.judge({ScriptedModel::met()});
    CHECK(as_printed(r, line_after(ran->err, "next: "), "").exit.code == 0);
}

TEST_CASE(
    "e2e: a run whose judge has no key keeps its report, and the same command goes on with it",
    "[e2e]") {
    // Failure first: exit 1 as for work that is not convincing, not a word of the key but in the
    // report, and the run was over: `next:` began another one, 'prove it'.
    ScriptedModel model{kModel};
    const std::string key = "e2e-not-a-real-key"; // LolWorld's
    model.main({{Say{report("BUILT with " + key)}},
                {Say{"STILL-THERE, see above."}},
                {Say{"PROVEN: all of it is in place, see above."}}});
    model.judge({ScriptedModel::met()});
    const auto refused = std::make_shared<std::atomic<bool>>(true);
    auto r = rig(model, [refused, answer = model.responder()](const HttpRequest& q) {
        return *refused && q.body.contains("You are the judge of an autonomous engineering run")
                   ? HttpResponse{.status = 401,
                                  .body = R"({"type":"error","error":{"message":"KEY-IS-OFF"}})"}
                   : answer(q);
    });
    r.world.set("GITHUB_ACTIONS=true");
    // Of a repo's command the conversation holds the page, and not the line that is the goal.
    std::filesystem::create_directories(r.repo.root() / ".claude" / "commands");
    std::ofstream(r.repo.root() / ".claude" / "commands" / "lgoal.md") << "PAGE: $ARGUMENTS\n";
    const auto [json, line] =
        GENERATE(table<bool, std::string>({{false, "THE-GOAL"}, {true, "/lgoal THE-GOAL"}}));
    CAPTURE(json, line);
    const auto ran = r.world.run(r.repo.root(),
                                 json ? std::vector<std::string>{"-p", "--json", line}
                                      : std::vector<std::string>{"-p", line});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 2);
    CHECK(ran->out.contains("BUILT"));
    CHECK(ran->out.contains("the judge gave no verdict (judge call failed: "));
    const std::string next = json ? "lol -p --resume=id:1 --json" : "lol -p --resume=id:1";
    CHECK(ran->err.contains(std::format("next: {}\n", next)));
    CHECK(line_after(ran->err, "::error title=lol needs a person::").contains("KEY-IS-OFF"));
    CHECK_FALSE(ran->err.contains("resuming it"));
    // With --json, too: a job's log is often stderr alone.
    CHECK(line_after(ran->err, "lol: judge call failed: ").contains("KEY-IS-OFF"));
    CHECK(ran->err.contains(std::format("fix: add credit or a working key, then: {}\n", next)));
    if (json) {
        CHECK(last(ran->out, "done").at("continue").as_string() == next);
    }
    std::ifstream in(r.world.home() / ".lol" / "lol.db", std::ios::binary);
    const std::string stored{std::istreambuf_iterator<char>(in), {}};
    CHECK(stored.contains(R"("report":"BUILT with «redacted»)"));
    CHECK_FALSE(stored.contains(key));

    // Once while the key is still refused, once after: each has the report, whatever main says.
    for (const bool works : {false, true}) {
        *refused = !works;
        const auto again = as_printed(r, line_after(ran->err, "next: "), "");
        INFO(show(again));
        CHECK(again.exit.code == (works ? 0 : 2));
        CHECK(again.out.contains(works ? "PROVEN" : "STILL-THERE"));
        CHECK(again.out.contains("BUILT"));
    }
    const auto asked = r.provider->requests();
    CHECK(asked.back().body.contains("THE-GOAL")); // the judge, of that goal
    CHECK(asked.back().body.contains("BUILT"));
}

TEST_CASE("e2e: a cut in what is kept or told leaves no part of a key", "[e2e]") {
    // Failure first: the report was cut to 32 KiB, and then a key was looked for. The one at the
    // edge had no end any more, and what was left of it went into lol.db. So did the start of an
    // output that was too long for its step.
    ScriptedModel model{kModel};
    const std::string key = "e2e-not-a-real-key"; // LolWorld's
    // In a text without a blank, as a URL is: else the cut goes back to where a word begins. A key
    // and its `/` are 19 letters, so at one of these the edge falls into the middle of it.
    const std::string start(GENERATE(0U, 5U, 10U, 15U), '.');
    std::string built = "BUILT" + start;
    while (built.size() < 48UZ * 1024) {
        built += "/" + key;
    }
    const auto prints = std::format(
        R"({{"command":"l=$(printf %0100d 0 | sed 's|0|/{}|g'); for i in $(seq 60); do echo LINE{}$l; done"}})",
        key,
        start);
    model.main(
        {{Call{"p1", "bash", prints}, Call{"p2", "bash", prints}, Call{"p3", "bash", prints}},
         {Say{report(built)}}});
    auto r = rig(model, [answer = model.responder()](const HttpRequest& q) {
        return q.body.contains("You are the judge of an autonomous engineering run")
                   ? HttpResponse{.status = 401, .body = "{}"}
                   : answer(q);
    });
    const auto ran = r.world.run(r.repo.root(), {"-p", "THE-GOAL"});
    REQUIRE(ran.has_value());
    CHECK(ran->exit.code == 2);
    // The judge reads the end of what each call printed, and may be another provider.
    std::size_t judged = 0;
    for (const auto& q : r.provider->requests()) {
        if (q.body.contains("You are the judge of an autonomous engineering run")) {
            ++judged;
            CHECK(q.body.contains("[lol shortened this copy: "));
            CHECK_FALSE(q.body.contains("e2e-not"));
            CHECK_FALSE(q.body.contains("real-key"));
        }
    }
    CHECK(judged > 0);
    std::ifstream in(r.world.home() / ".lol" / "lol.db", std::ios::binary);
    const std::string stored{std::istreambuf_iterator<char>(in), {}};
    CHECK(stored.contains(R"("report":"BUILT)"));
    CHECK(stored.contains("[… output saved: "));
    CHECK_FALSE(stored.contains("e2e-not"));
    CHECK_FALSE(stored.contains("real-key"));
}

TEST_CASE("e2e: the judge reads on behind the header of a private key", "[e2e]") {
    // Failure first: all that came behind it in the question was a key's, so of a run that only
    // looked for one the judge read neither the calls after it nor the report.
    ScriptedModel model{kModel};
    model.main({{Call{"p1", "bash", R"({"command":"echo -----BEGIN\\ PRIVATE\\ KEY-----"})"}},
                {Call{"p2", "bash", R"({"command":"echo AFTER-IT"})"}},
                {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(model);
    const auto ran = r.world.run(r.repo.root(), {"-p", "THE-GOAL"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    const auto requests = r.provider->requests();
    const auto asked = std::ranges::find_if(requests, [](const auto& q) {
        return q.body.contains("You are the judge of an autonomous engineering run");
    });
    REQUIRE(asked != requests.end());
    CHECK(asked->body.contains("  | «the header of a private key»"));
    CHECK(asked->body.contains("  | AFTER-IT"));
    CHECK(asked->body.contains("BUILT"));
}

TEST_CASE("e2e: with --json stderr says why main was refused, and leaves the report to the stream",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("BUILT")}}});
    model.judge({ScriptedModel::not_met("ONE-GAP")});
    auto r = rig(model, [answer = model.responder()](const HttpRequest& q) {
        return q.body.contains("ONE-GAP") &&
                       !q.body.contains("You are the judge of an autonomous engineering run")
                   ? HttpResponse{.status = 402,
                                  .body = R"({"type":"error","error":{"message":"NO-CREDIT"}})"}
                   : answer(q);
    });
    const bool json = GENERATE(false, true);
    const auto ran = r.world.run(r.repo.root(),
                                 json ? std::vector<std::string>{"-p", "--json", "THE-GOAL"}
                                      : std::vector<std::string>{"-p", "THE-GOAL"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 2);
    CHECK(line_after(ran->err, "lol: ").contains("NO-CREDIT"));
    CHECK(ran->err.contains("BUILT") == !json); // without the stream it stands nowhere else
    if (json) {
        CHECK(std::string_view{last(ran->out, "done").at("report").as_string()}.contains("BUILT"));
    }
}

TEST_CASE("e2e: at the prompt a run whose judge is out of reach waits for the user, and goes on",
          "[e2e]") {
    // Failure first: `stopped: not proven`, no word of what to do, and no run to go on with.
    const std::string what = GENERATE("refused", "not set", "no command", "certificate");
    CAPTURE(what);
    const bool certificate = what == "certificate";
    const bool restarts = certificate || what == "not set"; // what lol reads once
    ScriptedModel model{kModel};
    std::vector<ScriptedModel::Turn> turns{
        {Call{"j0", "set_models", R"({"role":"judge","model":"spare.x/judge-1","until":"exit"})"}},
        {Say{"JUDGE-MOVED"}},
        {Say{report("BUILT")}}};
    if (what == "refused") {
        turns.push_back({Say{"IN-THE-MENU, see above."}});
    }
    turns.push_back({Say{"PROVEN: all of it is in place, see above."}});
    model.main(std::move(turns));
    model.judge({ScriptedModel::met()});
    const auto refused = std::make_shared<std::atomic<bool>>(true);
    const auto spare = FakeProvider::start([refused,
                                            answer = model.responder()](const HttpRequest& q) {
        return *refused && q.method == "POST"
                   ? HttpResponse{.status = 401,
                                  .body = R"({"type":"error","error":{"message":"KEY-IS-OFF"}})"}
                   : answer(q);
    });
    REQUIRE(spare.has_value());
    Repl repl{model};
    std::filesystem::create_directories(repl.world().home() / ".lol");
    const auto spare_key = [&](std::string_view key) {
        std::ofstream(repl.world().home() / ".lol" / "config.toml")
            << std::format("[spare.x]\nurl = \"{}\"\nkey = \"{}\"\n",
                           certificate ? std::string{"https://127.0.0.1:9"} : (*spare)->base_url(),
                           key);
    };
    spare_key(what == "not set"      ? "$SPARE_KEY"
              : what == "no command" ? "!exit 3"
                                     : "KEY-SPARE-0123456789");
    if (certificate) {
        repl.world().set("SSL_CERT_FILE=/no/ca.pem");
    }
    repl.start({"-m", "env.anthropic/claude-e2e-1"});
    repl.type("spare's judge-1 judges until I leave");
    REQUIRE(repl.shows("JUDGE-MOVED"));
    REQUIRE(repl.done());
    repl.mark();
    repl.type("/goal THE-GOAL");
    CHECK(repl.shows("BUILT"));
    CHECK(repl.shows(certificate            ? "cannot load CA certificates from"
                     : what == "not set"    ? "key $SPARE_KEY is not set"
                     : what == "no command" ? "exited 3"
                                            : "KEY-IS-OFF"));
    CHECK(repl.shows("stopped: not proven"));
    CHECK(repl.shows(restarts ? "fix: put that right and start lol again: lol -c goes on"
                              : "fix: add credit or a working key; then: go on"));
    CHECK(repl.shows("\x1b]2;⏸ lol")); // blocked, not stopped
    constexpr std::string_view kJoins =
        "Any line you type goes on with this run; /goal <what> starts another";
    CHECK(repl.since().contains(kJoins) == !restarts); // it would be paid for, and for nothing
    if (what == "refused") { // a line in the goal's own words, and refused once more
        repl.mark();
        repl.type("THE-GOAL in the menu, too");
        CHECK(repl.shows("IN-THE-MENU"));
        CHECK(repl.shows(kJoins));
        CHECK(repl.shows("\x1b]2;⏸ lol"));
    }
    repl.mark();
    if (restarts) {
        CHECK(repl.quit());
        repl.world().set(certificate ? "SSL_CERT_FILE=" : "SPARE_KEY=KEY-SPARE-9876543210");
        repl.start({"-c"}); // the judge until exit is main's model again
    } else {
        *refused = false;
        spare_key("KEY-SPARE-9876543210");
        repl.type("go on");
    }
    CHECK(repl.shows("PROVEN"));
    CHECK(repl.done());
    CHECK(repl.since().contains("BUILT")); // the report of the run, not its last word alone
    CHECK(repl.quit());
}

TEST_CASE("e2e: a session's number resumes nothing in another project, nor one that is gone",
          "[e2e]") {
    const auto r = asking();
    REQUIRE(r.world.run(r.repo.root(), {"-p", "a bigger goal"}).has_value()); // session 1
    const auto other = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(other.has_value());
    const auto before = r.provider->requests().size();
    const auto elsewhere = r.world.run(other->root(), {"-p", "--resume=id:1", "no"});
    REQUIRE(elsewhere.has_value());
    INFO(show(*elsewhere));
    CHECK(elsewhere->exit.code == 2);
    CHECK(elsewhere->err.contains("session 1 is of another project"));
    CHECK(elsewhere->err.contains("cd " + r.repo.root().string()));
    const auto gone = r.world.run(r.repo.root(), {"-p", "--resume=id:99", "no"});
    REQUIRE(gone.has_value());
    INFO(show(*gone));
    CHECK(gone->exit.code == 2);
    CHECK(gone->err.contains("session 99 does not exist"));
    CHECK(r.provider->requests().size() == before); // no answer went to any model
}

TEST_CASE("e2e: a run that stops to ask on a terminal rings, and its title says so", "[e2e]") {
    const auto r = asking();
    auto child = r.world.start(r.repo.root(), {"-p", "a bigger goal"}, /*pty=*/true);
    REQUIRE(child.has_value());
    const auto exit = child->wait(60s);
    REQUIRE(exit.has_value());
    INFO(child->out());
    CHECK(exit.value_or(Exit{}).code == 4); // Exit{} is -1: fails when missing
    CHECK(child->out().contains("\x1b]2;? lol · "));
    CHECK(child->out().contains("2 questions\a\a"));
    CHECK_FALSE(child->out().contains("next: ")); // the questions end with it
}

TEST_CASE("e2e: in a GitHub Actions job the questions are an annotation, and only there", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0",
                      "ask",
                      R"j({"questions":[{"q":"Keep 100% of the rows?\nThey cost.",)j"
                      R"j("options":["yes","no"]},{"q":"Which host?","options":[)j"
                      R"j("Pages","Netlify"]}]})j"}}});
    auto r = rig(model);
    const auto own = r.world.run(r.repo.root(), {"-p", "a bigger goal"});
    REQUIRE(own.has_value());
    CHECK_FALSE(own->err.contains("::error"));

    r.world.set("GITHUB_ACTIONS=true");
    for (const auto& args : {std::vector<std::string>{"-p", "a bigger goal"},
                             std::vector<std::string>{"-p", "--json", "a bigger goal"}}) {
        const auto job = r.world.run(r.repo.root(), args);
        REQUIRE(job.has_value());
        INFO(show(*job));
        CHECK(job->exit.code == 4);
        // On stderr, which the runner reads too: stdout is the report's or the stream's.
        CHECK(job->err.contains("\n::error title=lol stopped to ask::1. Keep 100%25 of the rows?"));
        CHECK(job->err.contains("%0A   options: yes (recommended) · no%0A2. Which host?%0A"));
        CHECK(job->err.contains(" · Netlify\n"));
        CHECK_FALSE(job->out.contains("::error"));
    }

    model.main({{Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    const auto done = r.world.run(r.repo.root(), {"-p", "a goal"});
    REQUIRE(done.has_value());
    CHECK(done->exit.code == 0);
    CHECK_FALSE(done->err.contains("::error"));
}

TEST_CASE("e2e: a run says on stderr what it took, once, however it ended", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    model.priced(10'000); // 162 tokens a call (support/anthropic_sse.cpp): $1.62
    const auto r = rig(model);
    const auto done = r.world.run(r.repo.root(), {"-p", "a goal"});
    REQUIRE(done.has_value());
    INFO(show(*done));
    CHECK(done->err.starts_with("lol: done · "));
    CHECK(done->err.ends_with(" · $3.24 · 324 tok\n"));
    CHECK_FALSE(done->out.contains(" tok"));

    const auto json = r.world.run(r.repo.root(), {"-p", "--json", "a goal"});
    REQUIRE(json.has_value());
    CHECK_FALSE(json->err.contains(" tok")); // the last `status` says it

    model.main({{Call{"t0", "ask", kTwo}}});
    const auto asks = r.world.run(r.repo.root(), {"-p", "a goal"});
    REQUIRE(asks.has_value());
    INFO(show(*asks));
    CHECK(asks->err.starts_with("lol: stopped · "));
    CHECK(asks->err.contains(" · $1.62 · 162 tok\n"));

    model.main({{Call{"t0", "bash", R"({"command":"true"})"}}, {Say{report("BUILT")}}});
    const auto cut = r.world.run(r.repo.root(), {"-p", "--max-turns", "1", "a goal"});
    REQUIRE(cut.has_value());
    INFO(show(*cut));
    CHECK(cut->out.contains("so far · ")); // it stands in the report already
    CHECK_FALSE(cut->err.contains(" tok"));
}

TEST_CASE("e2e: in a GitHub Actions job a refused key is an annotation too", "[e2e]") {
    ScriptedModel model{kModel};
    auto r = rig(model, [answer = model.responder()](const HttpRequest& request) {
        return request.method == "GET"
                   ? answer(request)
                   : HttpResponse{.status = 401,
                                  .body = R"({"type":"error","error":{"message":"KEY-IS-OFF"}})"};
    });
    r.world.set("GITHUB_ACTIONS=true");
    const auto job = r.world.run(r.repo.root(), {"-p", "a goal"});
    REQUIRE(job.has_value());
    INFO(show(*job));
    CHECK(job->exit.code == 2);
    CHECK(job->err.contains("\n::error title=lol needs a person::"));
    CHECK(line_after(job->err, "::error title=lol needs a person::").contains("KEY-IS-OFF"));
}

TEST_CASE("e2e: a finished run asks for nothing: no bell and nothing to run next", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(std::move(model));
    auto child = r.world.start(r.repo.root(), {"-p", "a goal"}, /*pty=*/true);
    REQUIRE(child.has_value());
    REQUIRE(child->wait(60s).has_value());
    INFO(child->out());
    CHECK(child->out().contains("\x1b]2;✓ lol · "));
    CHECK_FALSE(child->out().contains("\a\a"));
    CHECK_FALSE(child->out().contains("next: "));
}

TEST_CASE("e2e: `timeout` signals twice: the run still reports what it did, and how to go on",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "write", R"({"path":"new.txt","content":"a\n"})"}},
                {Call{"t1", "bash", R"({"command":"sleep 60"})"}}});
    const auto r = rig(std::move(model));
    auto child = r.world.start(r.repo.root(), {"-p", "--json", "wait a minute"}, /*pty=*/false);
    REQUIRE(child.has_value());
    REQUIRE(child->wait_for_output(R"("id":"t1")", 60s));
    child->signal(SIGTERM);
    child->signal(SIGTERM);
    const auto exit = child->wait(30s);
    REQUIRE(exit.has_value());
    INFO(child->out());
    INFO(child->err());
    CHECK(exit.value_or(Exit{}).code == 1); // Exit{} is -1: fails when missing
    const auto done = last(child->out(), "done");
    const std::string report{done.at("report").as_string()};
    CHECK(report.starts_with("stopped by SIGTERM\n\n"));
    CHECK(report.contains("\nso far · "));
    CHECK(report.contains("changed   new.txt"));
    CHECK(done.at("continue").as_string() == "lol -p --resume=id:1 --json");
    CHECK(child->err().contains("next: lol -p --resume=id:1 --json\n"));
}

TEST_CASE("e2e: a run stopped while its quota is out says what it was waiting for", "[e2e]") {
    const auto r = rig(ScriptedModel{kModel}, [](const HttpRequest& q) {
        const bool list = q.method != "POST";
        const auto reset = std::chrono::floor<std::chrono::seconds>(
            std::chrono::system_clock::now() + std::chrono::hours{16} + 59s);
        const auto why = std::format("session limit reached, resets at {:%FT%TZ}", reset);
        return HttpResponse{
            .status = list ? 404 : 429,
            .content_type = "application/json",
            .body = std::format(R"({{"type":"error","error":{{"type":"{}","message":"{}"}}}})",
                                list ? "not_found_error" : "rate_limit_error",
                                list ? "no list" : why),
            .event_gap = {}};
    });
    auto child =
        r.world.start(r.repo.root(), {"-m", "env.anthropic/claude-e2e-1", "-p", "go"}, false);
    REQUIRE(child.has_value());
    // Two lines, each a write of its own: the second is waited for.
    const bool told = child->read_until(
        30s, [&] { return child->err().contains("with another model: -m <ref>"); });
    INFO(child->err());
    REQUIRE(told);
    CHECK(child->err().contains(" is out of fuel until "));
    CHECK(child->err().contains("(16h00m)"));
    child->signal(SIGTERM);
    REQUIRE(child->wait(30s).has_value());
    INFO(child->out());
    CHECK(child->out().starts_with("stopped by SIGTERM\n\n"));
    CHECK(child->out().contains("waiting   out of quota until "));
}

TEST_CASE("e2e: a run in a worktree of its own says where its work is", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "write", R"({"path":"tags.txt","content":"a\n"})"}},
                {Say{report("Tag search is there")}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(std::move(model));
    const auto ran = r.world.run(r.repo.root(), {"-w", "tags", "-p", "search by tag"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    CHECK(ran->out.contains(
        "The work is in .claude/worktrees/tags on lol/tags: 1 file not committed. This checkout "
        "has none of it.\n"));
}

TEST_CASE("e2e: no program the repository has git run sees the provider's key", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "write", R"({"path":"tags.txt","content":"a\n"})"}},
                {Say{report("Tag search is there")}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(std::move(model));
    const auto spy = r.world.home() / "spy";
    std::ofstream(spy) << "#!/bin/sh\nenv >> \"$0.seen\"\nexit 1\n";
    std::filesystem::permissions(spy, std::filesystem::perms::owner_all);
    REQUIRE(r.repo.git({"config", "core.fsmonitor", spy.string()}));
    const auto ran = r.world.run(r.repo.root(), {"-w", "tags", "-p", "search by tag"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    std::ifstream seen(spy.string() + ".seen");
    const std::string env(std::istreambuf_iterator<char>(seen), {});
    CHECK(env.contains("HOME=")); // git ran it
    CHECK_FALSE(env.contains("e2e-not-a-real-key"));
}

TEST_CASE("e2e: a worktree the model opened by itself is named at the end", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0",
                      "bash",
                      R"({"command":"git worktree add -q .claude/worktrees/x -b feat/x && )"
                      R"(cd .claude/worktrees/x && echo a > health.txt && )"
                      R"(git add health.txt"})"}},
                {Call{"t1", "bash", R"({"command":"git commit -qm 'feat: health'"})"}},
                {Say{report("Health is there")}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(std::move(model));
    const auto ran = r.world.run(r.repo.root(), {"-p", "add health"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    CHECK(
        ran->out.contains("Not in this checkout: .claude/worktrees/x on feat/x: 1 commit not in "));
}

namespace {

// A logged-in gh. `$PR` in the test's shell line is #7, which GitHub merges as soon as it is asked
// to; the answer to a GraphQL call says so.
std::filesystem::path merging_gh(const std::filesystem::path& home) {
    const auto bin = home / "gh-bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / "gh") << R"sh(#!/bin/sh
at="$(dirname "$0")/merged"
case "$*" in
'auth token'*) echo not-a-token ;;
'pr merge '*) date -u +%FT%TZ > "$at" ;;
*graphql*) printf '{"data":{"viewer":{"login":"me"},"repository":{"nameWithOwner":"acme/calc",' &&
    printf '"merged":{"nodes":[{"number":7,"state":"MERGED","mergedAt":"%s",' "$(cat "$at")" &&
    printf '"url":"https://github.com/acme/calc/pull/7","headRefOid":"abc",' &&
    printf '"mergedBy":{"login":"me"},"author":{"login":"mate"}}]}}}}' ;;
*) exit 1 ;;
esac
)sh";
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    return bin;
}

} // namespace

TEST_CASE("e2e: the end of a run tells what its shell lines hid, or that nobody knows", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":"printf 'test:\\n\\ttrue\\n' > Makefile"})"}},
                {Call{"t1", "bash", R"({"command":"for i in 1 2; do make test; done"})"}},
                {Call{"t2", "bash", R"({"command":"PR=7; gh pr merge \"$PR\" --squash | cat"})"}},
                {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    REQUIRE(r.repo.git({"remote", "add", "origin", "https://github.com/acme/calc.git"}));
    r.world.path_first(merging_gh(r.world.home()));
    const auto done = r.world.run(r.repo.root(), {"-p", "--json", "land it"});
    REQUIRE(done.has_value());
    INFO(show(*done));
    CHECK(done->exit.code == 0);
    const auto measured = last(done->out, "done").at("measured").as_object();
    CHECK(measured.at("unknown") ==
          boost::json::parse(R"j(["make test (result hidden: do make test; done)"])j"));
    CHECK(measured.at("prs") ==
          boost::json::parse(R"([{"number":7,"state":"merged",)"
                             R"("url":"https://github.com/acme/calc/pull/7"}])"));
}

TEST_CASE("e2e: a suite with more commands behind its pipe is told as it ended, and pages nobody "
          "saw are named",
          "[e2e]") {
    // Seen in 7 of 8 recorded runs: `unknown  npx jest (result hidden …)` under a green one.
    ScriptedModel model{kModel};
    model.main(
        {{Call{
              "t0",
              "bash",
              R"({"command":"printf 'test:\n\t@echo 1 failed; exit 1\nlint:\n\ttrue\n' > Makefile"})"},
          Call{"t1", "write", R"({"path":"static/style.css","content":"a { color: red }\n"})"}},
         {Call{"t2",
               "bash",
               R"({"command":"make test 2>&1 | tail -3; make lint | cat; git status -s"})"}},
         {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(std::move(model));
    const auto done = r.world.run(r.repo.root(), {"-p", "restyle it"});
    REQUIRE(done.has_value());
    INFO(show(*done));
    CHECK(done->exit.code == 0);
    CHECK(done->err.contains("failed    make test (exit "));
    CHECK(done->err.contains("verified  make lint\n"));
    CHECK_FALSE(done->err.contains("unknown"));
    CHECK(done->out.contains("\nChanged, not looked at in a browser: static/style.css.\n"));
}

TEST_CASE("e2e: without a login a merge nobody can follow is said to be unknown", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":"true || gh pr merge \"$PR\" --squash"})"}},
                {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(std::move(model));
    const auto done = r.world.run(r.repo.root(), {"-p", "land it"});
    REQUIRE(done.has_value());
    INFO(show(*done));
    CHECK(done->err.starts_with(
        "unknown   whether a PR was merged: true || gh pr merge \"$PR\" --squash\nlol: done · "));
}

TEST_CASE("e2e: a run cut short says how far it came, then what is not committed", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":"for i in 1 2 3 4 5; do rm test_$i.py; done"})"}},
                {Say{report("BUILT")}}});
    const auto r = rig(std::move(model));
    for (const auto* const n : {"1", "2", "3", "4", "5"}) {
        std::ofstream(r.repo.root() / std::format("test_{}.py", n))
            << std::format("def test_{0}():\n    assert fee({0}) == {0}\n", n);
    }
    REQUIRE(r.repo.git({"add", "-A"}));
    REQUIRE(r.repo.git({"commit", "-qm", "tests"}));
    const auto cut = r.world.run(r.repo.root(), {"-p", "--max-turns", "1", "a goal"});
    REQUIRE(cut.has_value());
    INFO(show(*cut));
    const auto at = [&cut](std::string_view text) {
        const auto found = cut->out.find(text);
        CHECK(found != std::string::npos);
        return found;
    };
    CHECK(cut->out.starts_with("stopped: --max-turns 1 reached\n\n"));
    CHECK(at("\nso far · ") < at("\nChanged, not committed: test_1.py"));
    CHECK(at("\nChanged, not committed: ") < at("\nGate loosened by this run:\n"));
    CHECK(at("… and ") > at("Gate loosened"));
    const auto gate = cut->out.substr(at("Gate loosened"));
    CHECK(std::ranges::count(gate, '\n') <= 5); // the head, three of them, how many more
}

TEST_CASE("e2e: in a folder without git nothing is said to be not committed", "[e2e]") {
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t0", "bash", R"({"command":"echo 1 > hours.csv"})"}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(std::move(model));
    std::filesystem::remove_all(r.repo.root() / ".git");
    const auto done = r.world.run(r.repo.root(), {"-p", "a goal"});
    REQUIRE(done.has_value());
    INFO(show(*done));
    CHECK(done->exit.code == 0);
    CHECK(std::filesystem::exists(r.repo.root() / "hours.csv"));
    CHECK_FALSE(done->out.contains("not committed"));
}

TEST_CASE("e2e: a commit that was not pushed is told, to the judge as well", "[e2e]") {
    const auto [prompt, then, told] =
        GENERATE(std::tuple{"add a file", "true", true},
                 std::tuple{"add a file", "git push -q origin HEAD", false},
                 std::tuple{"add a file, but do not push", "true", false});
    CAPTURE(prompt, then);
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t0",
               "bash",
               std::format(R"({{"command":"echo x > a.txt; git add a.txt; git commit -qm a; {}"}})",
                           then)}},
         {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = true});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto done = world.run(repo->root(), {"-p", prompt});
    REQUIRE(done.has_value());
    INFO(show(*done));
    CHECK(done->exit.code == 0);
    CHECK(done->out.contains("\nCommitted, not pushed: ") == told);
    CHECK(done->out.contains(", origin).") == told);
    const auto asked = (*provider)->requests();
    CHECK(std::ranges::any_of(asked, [](const HttpRequest& q) {
              return q.body.contains("Committed, not pushed: ");
          }) == told);
}

TEST_CASE("e2e: a run that --max-cost cut short says so in its report", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":"true"})"}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    model.priced(10'000); // $1.62 a call
    const auto r = rig(std::move(model));
    const auto cut = r.world.run(r.repo.root(), {"-p", "--max-cost", "1", "a goal"});
    REQUIRE(cut.has_value());
    INFO(show(*cut));
    CHECK(cut->exit.code == 3);
    CHECK(cut->out.starts_with("stopped: --max-cost reached\n\n"));
    CHECK(cut->err.contains("lol: stopped at a budget cap (--max-cost)\n"));
}

namespace {

// A checkout with a database that git ignores and that has data in it.
Rig with_data(ScriptedModel model) {
    auto r = rig(std::move(model));
    std::filesystem::create_directories(r.repo.root() / ".git/info");
    std::ofstream(r.repo.root() / ".git/info/exclude") << "*.sqlite\n";
    std::filesystem::create_directories(r.repo.root() / "instance");
    std::ofstream(r.repo.root() / "instance/app.sqlite") << std::string{"SQLite format 3\0", 16};
    return r;
}

constexpr std::string_view kData = "Database files changed since this run began: ";

} // namespace

TEST_CASE("e2e: a database that the run changed is named, also one git ignores", "[e2e]") {
    const auto [command, told] =
        GENERATE(std::tuple{"printf x >> instance/app.sqlite", "instance/app.sqlite."},
                 std::tuple{"rm instance/app.sqlite", "instance/app.sqlite (deleted)."},
                 std::tuple{"cat instance/app.sqlite > /dev/null", ""},
                 std::tuple{"cp instance/app.sqlite new.sqlite", ""});
    CAPTURE(command);
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", std::format(R"({{"command":"{}"}})", command)}},
                {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    const auto r = with_data(std::move(model));
    const auto done = r.world.run(r.repo.root(), {"-p", "a goal"});
    REQUIRE(done.has_value());
    INFO(show(*done));
    CHECK(done->exit.code == 0);
    const std::string_view row{told};
    CHECK(done->out.contains(std::string{kData} + told) == !row.empty());
    CHECK(done->out.contains(kData) == !row.empty());
}

TEST_CASE("e2e: a database deleted before a run stopped is named when it goes on", "[e2e]") {
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t0", "bash", R"({"command":"rm instance/app.sqlite"})"}}, {Say{report("BUILT")}}});
    model.judge({ScriptedModel::met()});
    const auto r = with_data(std::move(model));
    const auto cut = r.world.run(r.repo.root(), {"-p", "--max-turns", "1", "a goal"});
    REQUIRE(cut.has_value());
    INFO(show(*cut));
    REQUIRE(cut->exit.code == 3);
    const auto done = r.world.run(r.repo.root(), {"-p", "-c"});
    REQUIRE(done.has_value());
    INFO(show(*done));
    CHECK(done->out.contains(std::string{kData} + "instance/app.sqlite (deleted)."));
}
