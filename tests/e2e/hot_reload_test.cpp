// Hot reload (docs/idea/08 § When a change takes effect): what lol loaded at start is read again
// when it changes on disk, at the point each source takes effect. The Session as the REPL opens it.
#include "lol/app/session.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/live_session.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"
#include <unistd.h>

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::e2e;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

Say report(std::string_view first) {
    return Say{std::string{first} + "\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                                    "nothing.\nNext: nothing."};
}

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

// A `bash` call that writes `text` to `rel` in the checkout: an edit made while the run works.
Call writes(std::string id, std::string_view rel, std::string_view text) {
    const boost::json::object args{{"command",
                                    std::format("mkdir -p \"$(dirname {0})\" && printf '%s' "
                                                "'{1}' > {0}",
                                                rel,
                                                text)}};
    return Call{std::move(id), "bash", boost::json::serialize(args)};
}

class Notices final : public agent::Observer {
public:
    void on_notice(std::string_view text) override {
        const std::scoped_lock lock(mutex_);
        said_.emplace_back(text);
    }

    [[nodiscard]] std::size_t with(std::string_view needle) const {
        const std::scoped_lock lock(mutex_);
        return static_cast<std::size_t>(
            std::ranges::count_if(said_, [&](const std::string& s) { return s.contains(needle); }));
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::string> said_;
};

std::unique_ptr<FakeProvider> start(const ScriptedModel& model) {
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    return std::move(*provider);
}

FixtureRepo calc() {
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    return std::move(*repo);
}

// Main's requests, in order: the ones whose system prompt holds the project's instructions.
std::vector<HttpRequest> main_requests(const FakeProvider& provider) {
    std::vector<HttpRequest> out;
    for (auto& r : provider.requests()) {
        if (r.method == "POST" && r.body.contains("<instructions path=")) {
            out.push_back(std::move(r));
        }
    }
    return out;
}

// The request's system prompt, as sent (text and cache marks).
std::string system_of(const HttpRequest& request) {
    const auto body = boost::json::parse(request.body);
    const auto* system = body.as_object().if_contains("system");
    return system == nullptr ? std::string{} : boost::json::serialize(*system);
}

// The request's tool block, as sent.
std::string tools_block(const HttpRequest& request) {
    const auto body = boost::json::parse(request.body);
    const auto* tools = body.as_object().if_contains("tools");
    return tools == nullptr ? std::string{} : boost::json::serialize(*tools);
}

// The names of the tools the request offered.
std::vector<std::string> tools_of(const HttpRequest& request) {
    std::vector<std::string> out;
    const auto body = boost::json::parse(request.body);
    if (const auto* tools = body.as_object().if_contains("tools"); tools && tools->is_array()) {
        for (const auto& tool : tools->as_array()) {
            if (const auto* name = tool.as_object().if_contains("name");
                name && name->is_string()) {
                out.emplace_back(name->as_string());
            }
        }
    }
    return out;
}

// The part of its system prompt that is cached on its own: all but the environment.
std::string cached_prompt_of(const HttpRequest& request) {
    const auto body = boost::json::parse(request.body);
    const auto* system = body.as_object().if_contains("system");
    if (system == nullptr || !system->is_array() || system->as_array().empty()) {
        return {};
    }
    const auto& block = system->as_array().front();
    return std::string{block.at("text").as_string()};
}

// So much (22k tokens) that writing it to the vendor's cache once more, behind a new system prompt,
// costs more than to be told what changed; and more than a summary keeps word for word.
std::string long_line(std::string_view first) {
    std::string out{first};
    while (out.size() < 90'000) {
        out += " some words";
    }
    return out;
}

constexpr std::string_view kNews = "changed since you last saw them";

std::size_t count(std::string_view text, std::string_view needle) {
    std::size_t n = 0;
    for (auto at = text.find(needle); at != std::string_view::npos;
         at = text.find(needle, at + needle.size())) {
        ++n;
    }
    return n;
}

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;
    SealedEnv env{world};

    explicit Rig(std::vector<ScriptedModel::Turn> turns)
        : model("claude-e2e-1")
        , provider(start(model.main(std::move(turns)).judge({ScriptedModel::met()})))
        , repo(calc())
        , world(provider->base_url()) {}

    [[nodiscard]] fs::path file(std::string_view rel) const { return repo.root() / rel; }
};

} // namespace

TEST_CASE("hot reload: after a short conversation an edited CLAUDE.md is in the next system prompt",
          "[app][e2e]") {
    const Rig r({{report("first")}, {report("second")}, {report("third")}});
    write(r.file("CLAUDE.md"), "RULE-ONE");
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("first").exit == app::Exit::done);
    const auto before = main_requests(*r.provider);
    REQUIRE_FALSE(before.empty());
    CHECK(system_of(before.back()).contains("RULE-ONE"));

    write(r.file("CLAUDE.md"), "RULE-TWO, now longer");
    CHECK(system_of(main_requests(*r.provider).back()).contains("RULE-ONE")); // nothing sent yet
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    const auto second = main_requests(*r.provider).back();
    CHECK(system_of(second).contains("RULE-TWO, now longer"));
    CHECK_FALSE(system_of(second).contains("RULE-ONE"));
    CHECK(count(second.body, kNews) == 0); // main was told nothing that this contradicts

    // Nothing changed: the same bytes, so the provider's prompt cache still holds.
    REQUIRE(session->run_line("third").exit == app::Exit::done);
    CHECK(system_of(main_requests(*r.provider).back()) == system_of(second));
    INFO(r.model.misses_text());
    CHECK(r.model.misses().empty());
}

TEST_CASE("hot reload: an instruction file edited during a run is one reminder, the prompt stays",
          "[app][e2e]") {
    const Rig r({{writes("w", "CLAUDE.md", "RULE-MID-RUN")},
                 {Call{"t", "bash", R"({"command":"true"})"}},
                 {report("first")},
                 {report("second")}});
    write(r.file("CLAUDE.md"), "RULE-AT-START");
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("first").exit == app::Exit::done);
    const auto sent = main_requests(*r.provider);
    REQUIRE(sent.size() >= 3);
    CHECK(count(sent[0].body, "changed since this run began") == 0);
    // The very next request after the call that wrote it, not a later one.
    CHECK(count(sent[1].body, "changed since this run began") == 1);
    const auto& last = sent.back();
    // Told once, at the step after the edit, and kept in the history from then on.
    CHECK(count(last.body, "changed since this run began") == 1);
    CHECK(count(last.body, "\\nRULE-MID-RUN\\n</instructions>") == 1); // the call wrote it too
    CHECK(system_of(last).contains("RULE-AT-START")); // the cached prefix did not move

    // The next run's system prompt has it, and no reminder repeats it.
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    const auto next = main_requests(*r.provider).back();
    CHECK(system_of(next).contains("RULE-MID-RUN"));
    CHECK(count(next.body, "changed since this run began") == 1);
}

TEST_CASE("hot reload: a long conversation keeps the prompt it is cached behind, and main is told",
          "[app][e2e]") {
    // Failure first: one edited line of CLAUDE.md, and the whole conversation was written to the
    // vendor's cache anew.
    Rig r({{report("one")},
           {report("two")},
           {report("three")},
           {report("four")},
           {report("five")},
           {report("six")}});
    r.model.counts_input();
    write(r.file("CLAUDE.md"), "RULE-ONE");
    const auto session = open_session(r.repo.root());
    const auto say = [&](const std::string& line) {
        REQUIRE(session->run_line(line).exit == app::Exit::done);
        return main_requests(*r.provider).back();
    };
    const auto first = say(long_line("first"));
    REQUIRE(cached_prompt_of(first).contains("RULE-ONE"));

    write(r.file("CLAUDE.md"), "RULE-TWO");
    write(r.file(".claude/skills/deploy/SKILL.md"),
          "---\nname: deploy\ndescription: DEPLOY-DESC\n---\nrun make deploy");
    const auto second = say("second");
    CHECK(cached_prompt_of(second) == cached_prompt_of(first));
    CHECK(count(second.body, kNews) == 1);
    CHECK(count(second.body, "\\nRULE-TWO\\n</instructions>") == 1);
    CHECK(count(second.body, "- deploy: DEPLOY-DESC") == 1);

    const auto third = say("third"); // told once
    CHECK(cached_prompt_of(third) == cached_prompt_of(first));
    CHECK(count(third.body, kNews) == 1);

    write(r.file("CLAUDE.md"), "RULE-ONE"); // taken back: the prompt is right, the news is not
    const auto fourth = say("fourth");
    CHECK(cached_prompt_of(fourth) == cached_prompt_of(first));
    CHECK(count(fourth.body, kNews) == 2);
    CHECK(fourth.body.rfind("RULE-ONE") > fourth.body.rfind("RULE-TWO"));

    // A summary writes the conversation anew: behind the prompt of now, and no news is left: it
    // keeps only what came after the long line.
    (void)say(long_line("fifth"));
    REQUIRE(session->compact_now().has_value());
    const auto sixth = say("sixth");
    CHECK(cached_prompt_of(sixth).contains("RULE-ONE"));
    CHECK(cached_prompt_of(sixth).contains("- deploy: DEPLOY-DESC"));
    CHECK(count(sixth.body, kNews) == 0);
    INFO(r.model.misses_text());
    CHECK(r.model.misses().empty());
}

TEST_CASE("hot reload: what main was told of its prompt is known to the lol that resumes",
          "[app][e2e]") {
    Rig r({{report("one")}, {report("two")}, {report("three")}, {report("four")}});
    r.model.counts_input();
    write(r.file("CLAUDE.md"), "RULE-ONE");
    const auto say = [&](app::Session& session, const std::string& line) {
        REQUIRE(session.run_line(line).exit == app::Exit::done);
        return main_requests(*r.provider).back();
    };
    std::string prompt;
    {
        const auto session = open_session(r.repo.root());
        prompt = cached_prompt_of(say(*session, long_line("first")));
        write(r.file("CLAUDE.md"), "RULE-TWO");
        CHECK(count(say(*session, "second").body, kNews) == 1);
    }
    cli::Run again;
    again.resume = "last";
    {
        const auto session = open_session(r.repo.root(), nullptr, again);
        const auto third = say(*session, "third");
        CHECK(cached_prompt_of(third) == prompt);
        CHECK(count(third.body, kNews) == 1); // in the conversation, not told again
    }
    write(r.file("CLAUDE.md"), "RULE-THREE"); // no lol is open
    const auto session = open_session(r.repo.root(), nullptr, again);
    const auto fourth = say(*session, "fourth");
    CHECK(cached_prompt_of(fourth) == prompt);
    CHECK(count(fourth.body, kNews) == 2);
    CHECK(count(fourth.body, "\\nRULE-THREE\\n</instructions>") == 1);
}

TEST_CASE("hot reload: what main was told is known also when the conversation is stored masked",
          "[app][e2e]") {
    // Failure first: the prompt said THREE, the last word in the conversation was TWO.
    const Rig r({{Call{"k", "bash", R"({"command":"echo e2e-not-a-real-key"})"}},
                 {writes("w", "CLAUDE.md", "RULE-TWO")},
                 {report("first")},
                 {report("second")}});
    write(r.file("CLAUDE.md"), "RULE-ONE");
    {
        const auto session = open_session(r.repo.root());
        REQUIRE(session->run_line("first").exit == app::Exit::done);
    }
    write(r.file("CLAUDE.md"), "RULE-THREE");
    cli::Run again;
    again.resume = "last";
    const auto session = open_session(r.repo.root(), nullptr, again);
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    const auto next = main_requests(*r.provider).back();
    CHECK(cached_prompt_of(next).contains("RULE-THREE"));
    CHECK(count(next.body, kNews) == 1);
    CHECK(count(next.body, "\\nRULE-THREE\\n</instructions>") == 2); // the prompt and the news
}

TEST_CASE("hot reload: an edit told during a run and taken back after it is told again",
          "[app][e2e]") {
    // Failure first: the prompt was right again, but the reminder of the last run stood after it.
    const Rig r({{writes("w", "CLAUDE.md", "RULE-MID-RUN")},
                 {Call{"t", "bash", R"({"command":"true"})"}},
                 {report("first")},
                 {report("second")}});
    write(r.file("CLAUDE.md"), "RULE-AT-START");
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("first").exit == app::Exit::done);
    write(r.file("CLAUDE.md"), "RULE-AT-START");
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    const auto next = main_requests(*r.provider).back();
    CHECK(system_of(next).contains("RULE-AT-START"));
    CHECK(count(next.body, kNews) == 1);
    CHECK(next.body.rfind("\\nRULE-AT-START\\n</instructions>") >
          next.body.rfind("\\nRULE-MID-RUN\\n</instructions>"));
}

TEST_CASE("hot reload: a command file added after start runs on the next line", "[app][e2e]") {
    const Rig r({{report("shouted")}});
    const auto session = open_session(r.repo.root());
    CHECK_FALSE(std::ranges::contains(session->command_names(), "shout"));
    write(r.file(".claude/commands/shout.md"), "SHOUT-BODY $ARGUMENTS");
    CHECK(std::ranges::contains(session->command_names(), "shout")); // Tab has it
    REQUIRE(session->run_line("/shout loud").exit == app::Exit::done);
    CHECK_FALSE(main_requests(*r.provider).empty());
    CHECK(main_requests(*r.provider).front().body.contains("SHOUT-BODY loud"));
}

TEST_CASE("hot reload: a skill added after start is in the next run's index", "[app][e2e]") {
    const Rig r({{report("first")}, {report("second")}});
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("first").exit == app::Exit::done);
    CHECK_FALSE(system_of(main_requests(*r.provider).back()).contains("DEPLOY-DESC"));
    write(r.file(".claude/skills/deploy/SKILL.md"),
          "---\nname: deploy\ndescription: DEPLOY-DESC\n---\nrun make deploy");
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    CHECK(system_of(main_requests(*r.provider).back()).contains("- deploy: DEPLOY-DESC"));
}

TEST_CASE("hot reload: a role file written during a run is the role of the next spawn",
          "[app][e2e]") {
    Rig r({{writes("w", ".claude/agents/auditor.md", "AUDITOR-BODY")},
           {Call{"t", "task", R"({"role":"auditor","prompt":"AUDIT-MARK the db","why":"test"})"}},
           {report("done")}});
    r.model.agent("AUDIT-MARK", {{Say{"audited"}}});
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("audit").exit == app::Exit::done);
    const auto told = sent_tool_result(r.provider->requests(), "t").value_or(SentToolResult{});
    INFO(told.text);
    CHECK_FALSE(told.is_error); // not "unknown role auditor"
    std::size_t with_role = 0;
    for (const auto& request : r.provider->requests()) {
        with_role += request.body.contains("AUDITOR-BODY\\n\\nAUDIT-MARK") ? 1U : 0U;
    }
    CHECK(with_role >= 1);
}

TEST_CASE("hot reload: a server added to a configured .mcp.json during a run is reconciled at the "
          "next step",
          "[app][e2e]") {
    const auto server = [](std::string_view name) {
        return std::format(R"("{}":{{"command":"{}"}})", name, std::string_view{LOL_E2E_FAKE_MCP});
    };
    const auto both = std::format(R"({{"mcpServers":{{{},{}}}}})", server("first"), server("fake"));
    const Rig r({{writes("w", ".mcp.json", both)},
                 {Call{"m", "mcp", R"({"action":"call","server":"fake","tool":"ping"})"}},
                 {report("pinged")}});
    // One server at start: the gateway is in the tool block the model sees from the first step.
    write(r.file(".mcp.json"), std::format(R"({{"mcpServers":{{{}}}}})", server("first")));
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("ping it").exit == app::Exit::done);
    const auto asked = main_requests(*r.provider);
    REQUIRE(asked.size() >= 2);
    CHECK(std::ranges::contains(tools_of(asked[0]), "mcp"));
    CHECK(std::ranges::contains(tools_of(asked[1]), "mcp")); // the request that called it
    const auto sent = sent_tool_result(r.provider->requests(), "m").value_or(SentToolResult{});
    INFO(sent.text);
    CHECK_FALSE(sent.is_error); // `fake` was added mid-run, and is there at the next step
    CHECK(sent.text.contains("pong"));
}

TEST_CASE("hot reload: the first MCP server added during a run is called at once, offered next run",
          "[app][e2e]") {
    const auto first = std::format(R"({{"mcpServers":{{"fake":{{"command":"{}"}}}}}})",
                                   std::string_view{LOL_E2E_FAKE_MCP});
    const Rig r({{writes("w", ".mcp.json", first)},
                 {Call{"m", "mcp", R"({"action":"call","server":"fake","tool":"ping"})"}},
                 {report("pinged")},
                 {report("next")}});
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("ping it").exit == app::Exit::done);
    const auto during = main_requests(*r.provider);
    REQUIRE(during.size() >= 3);
    // The tool block is the cached prefix: byte for byte the same through the run, no `mcp`.
    for (const auto& request : during) {
        CHECK(tools_block(request) == tools_block(during.front()));
        CHECK_FALSE(std::ranges::contains(tools_of(request), "mcp"));
    }
    const auto sent = sent_tool_result(r.provider->requests(), "m").value_or(SentToolResult{});
    INFO(sent.text);
    CHECK_FALSE(sent.is_error); // a call by name works at the next step
    CHECK(sent.text.contains("pong"));

    REQUIRE(session->run_line("again").exit == app::Exit::done);
    CHECK(std::ranges::contains(tools_of(main_requests(*r.provider).back()), "mcp"));
}

TEST_CASE("hot reload: config.toml swaps a provider at the next run; a broken one changes nothing",
          "[app][e2e]") {
    ScriptedModel model("claude-e2e-1");
    model
        .main({{report("first")},
               {report("second")},
               {report("rotated")},
               {report("third")},
               {report("fourth")}})
        .judge({ScriptedModel::met()});
    const auto a = start(model);
    const auto b = start(model);
    const auto repo = calc();
    const LolWorld world(a->base_url());
    const SealedEnv env{world};
    const auto config = world.home() / ".lol/config.toml";
    write(config,
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-OLD-0123456789\"\n", a->base_url()));
    Notices notices;
    cli::Run run;
    run.model = "alt/claude-e2e-1";
    const auto session = open_session(repo.root(), &notices, std::move(run));
    REQUIRE(session->run_line("first").exit == app::Exit::done);
    const auto on_a = main_requests(*a).size();
    REQUIRE(on_a >= 1);
    CHECK(main_requests(*b).empty());

    write(config,
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-NEW-0123456789\"\n", b->base_url()));
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    CHECK(main_requests(*a).size() == on_a); // the old entry is asked no more
    REQUIRE(main_requests(*b).size() >= 1);
    CHECK(main_requests(*b).back().header("x-api-key") == "KEY-NEW-0123456789");
    // The key the session used first is still a secret, though no provider names it any more.
    CHECK_FALSE(session->scrubber().scrub("sent KEY-OLD-0123456789").contains("KEY-OLD"));
    CHECK_FALSE(session->scrubber().scrub("sent KEY-NEW-0123456789").contains("KEY-NEW"));

    // The key alone rotated, at the same URL: the entry connects again with it.
    write(config,
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-ROT-0123456789\"\n", b->base_url()));
    REQUIRE(session->run_line("rotated").exit == app::Exit::done);
    CHECK(main_requests(*b).back().header("x-api-key") == "KEY-ROT-0123456789");
    CHECK_FALSE(session->scrubber().scrub("sent KEY-NEW-0123456789").contains("KEY-NEW"));
    CHECK_FALSE(session->scrubber().scrub("sent KEY-ROT-0123456789").contains("KEY-ROT"));

    write(config, "[alt\nurl = ");
    const auto on_b = main_requests(*b).size();
    REQUIRE(session->run_line("third").exit == app::Exit::done);
    CHECK(main_requests(*b).size() > on_b); // the config in use goes on
    // Said once per edit: a later run on the same broken file says nothing more.
    const auto on_b_later = main_requests(*b).size();
    REQUIRE(session->run_line("fourth").exit == app::Exit::done);
    CHECK(main_requests(*b).size() > on_b_later);
    CHECK(main_requests(*b).back().header("x-api-key") == "KEY-ROT-0123456789");
    CHECK(notices.with("lol goes on with the config it read before") == 1);
    INFO(model.misses_text());
    CHECK(model.misses().empty());
}

TEST_CASE("hot reload: a key the config adds is masked in the system prompt from the next run",
          "[app][e2e]") {
    ScriptedModel model("claude-e2e-1");
    model.main({{report("first")}, {report("second")}, {report("third")}})
        .judge({ScriptedModel::met()});
    const auto a = start(model);
    const auto repo = calc();
    const LolWorld world(a->base_url());
    const SealedEnv env{world};
    const auto config = world.home() / ".lol/config.toml";
    write(config,
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-OLD-0123456789\"\n", a->base_url()));
    write(repo.root() / "CLAUDE.md", "deploy with KEY-LATE-0123456789");
    cli::Run run;
    run.model = "alt/claude-e2e-1";
    auto session = open_session(repo.root(), nullptr, std::move(run));
    REQUIRE(session->run_line("first").exit == app::Exit::done);
    CHECK(system_of(main_requests(*a).back()).contains("KEY-LATE-0123456789")); // not a key yet

    // The config makes it a key; CLAUDE.md is not touched, yet the prompt must not carry it.
    write(config,
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-LATE-0123456789\"\n", a->base_url()));
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    const auto sent = main_requests(*a).back();
    CHECK(sent.header("x-api-key") == "KEY-LATE-0123456789");
    CHECK_FALSE(system_of(sent).contains("KEY-LATE-0123456789"));

    // Failure first: the masked prompt went by the hash of the old one, and the next resume, for
    // which nothing had changed, sent a new environment in front of the cached conversation.
    session.reset();
    cli::Run again;
    again.resume = "last";
    session = open_session(repo.root(), nullptr, std::move(again));
    REQUIRE(session->run_line("third").exit == app::Exit::done);
    CHECK(system_of(main_requests(*a).back()) == system_of(sent));
}

TEST_CASE("hot reload: a key the config adds goes out no more, whatever the vendor has cached",
          "[app][e2e]") {
    ScriptedModel model("claude-e2e-1");
    model.main({{report("first")}, {report("second")}, {report("third")}})
        .judge({ScriptedModel::met()})
        .counts_input();
    const auto a = start(model);
    const auto repo = calc();
    const LolWorld world(a->base_url());
    const SealedEnv env{world};
    const auto config = world.home() / ".lol/config.toml";
    write(config,
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-OLD-0123456789\"\n", a->base_url()));
    write(repo.root() / "CLAUDE.md", "deploy by hand");
    cli::Run run;
    run.model = "alt/claude-e2e-1";
    const auto session = open_session(repo.root(), nullptr, std::move(run));
    REQUIRE(session->run_line(long_line("first")).exit == app::Exit::done);
    write(repo.root() / "CLAUDE.md", "deploy with KEY-LATE-0123456789");
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    const auto told = main_requests(*a).back();
    REQUIRE(cached_prompt_of(told).contains("deploy by hand"));
    REQUIRE(told.body.contains("KEY-LATE-0123456789")); // in a reminder, and not a key yet

    write(config,
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-LATE-0123456789\"\n", a->base_url()));
    REQUIRE(session->run_line("third").exit == app::Exit::done);
    const auto sent = main_requests(*a).back();
    CHECK_FALSE(sent.body.contains("KEY-LATE-0123456789"));
    CHECK(cached_prompt_of(sent).contains("deploy with "));
}

TEST_CASE("hot reload: a key's env var the config adds is kept from a worktree's setup at once",
          "[app][e2e]") {
    ScriptedModel model("claude-e2e-1");
    model
        .main({{report("first")},
               {Call{"t",
                     "task",
                     R"({"role":"worker","worktree":"wt1","prompt":"IN-A-TREE","why":"test"})"}},
               {report("second")}})
        .agent("IN-A-TREE", {{Say{"Status: done"}}})
        .judge({ScriptedModel::met()});
    const auto a = start(model);
    const auto repo = calc();
    write(repo.root() / "CLAUDE.md", "## Commands\n```\n./setup.sh   # setup\n```\n");
    write(repo.root() / "setup.sh", "echo \"key=${LATE_KEY-none}\" > setup-saw\n");
    fs::permissions(repo.root() / "setup.sh", fs::perms::owner_all);
    REQUIRE(repo.git({"add", "CLAUDE.md", "setup.sh"}).has_value());
    REQUIRE(repo.git({"commit", "-q", "-m", "setup"}).has_value());
    LolWorld world(a->base_url());
    world.set("LATE_KEY=KEY-LATE-0123456789");
    const SealedEnv env{world};
    const auto config = world.home() / ".lol/config.toml";
    write(config,
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-OLD-0123456789\"\n", a->base_url()));
    cli::Run run;
    run.model = "alt/claude-e2e-1";
    const auto session = open_session(repo.root(), nullptr, std::move(run));
    REQUIRE(session->run_line("first").exit == app::Exit::done);

    write(config, std::format("[alt]\nurl = \"{}\"\nkey = \"$LATE_KEY\"\n", a->base_url()));
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    INFO(sent_tool_result(a->requests(), "t").value_or(SentToolResult{}).text);
    CHECK(repo.read(".claude/worktrees/wt1/setup-saw") == "key=none\n");
}

TEST_CASE("hot reload: a config.toml lol may no longer read keeps the old one, said once",
          "[app][e2e]") {
    if (::geteuid() == 0) {
        SKIP("root reads a directory without permission");
    }
    ScriptedModel model("claude-e2e-1");
    model.main({{report("first")}, {report("second")}, {report("third")}})
        .judge({ScriptedModel::met()});
    const auto a = start(model);
    const auto repo = calc();
    const LolWorld world(a->base_url());
    const SealedEnv env{world};
    // config.toml links into a dir whose search permission goes away: stat fails with EACCES.
    const auto locked = world.home() / "locked";
    write(locked / "config.toml",
          std::format("[alt]\nurl = \"{}\"\nkey = \"KEY-OLD-0123456789\"\n", a->base_url()));
    fs::create_directories(world.home() / ".lol");
    fs::create_symlink(locked / "config.toml", world.home() / ".lol/config.toml");

    struct Unlock {
        explicit Unlock(fs::path d) : dir(std::move(d)) {}

        fs::path dir;
        Unlock(const Unlock&) = delete;
        Unlock& operator=(const Unlock&) = delete;
        Unlock(Unlock&&) = delete;
        Unlock& operator=(Unlock&&) = delete;

        ~Unlock() {
            std::error_code ignored; // the temp dir's removal reports what is left
            fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ignored);
        }
    } const unlock{locked};

    Notices notices;
    cli::Run run;
    run.model = "alt/claude-e2e-1";
    const auto session = open_session(repo.root(), &notices, std::move(run));
    REQUIRE(session->run_line("first").exit == app::Exit::done);

    fs::permissions(locked, fs::perms::none, fs::perm_options::replace);
    REQUIRE(session->run_line("second").exit == app::Exit::done);
    REQUIRE(session->run_line("third").exit == app::Exit::done);
    CHECK(main_requests(*a).back().header("x-api-key") == "KEY-OLD-0123456789");
    CHECK(notices.with("lol goes on with the config it read before") == 1);
}

TEST_CASE("hot reload: /mcp names a server file that broke since, and its servers stay",
          "[app][e2e]") {
    const Rig r({{report("not asked")}});
    const std::string one = R"({"mcpServers":{"SERVER-ONE":{"command":"true"}}})";
    write(r.file(".mcp.json"), one);
    const auto session = open_session(r.repo.root());
    // Listed by a thread of the session's own, a moment after the start.
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (session->mcp_status().empty() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(session->mcp_status().size() == 1);
    write(r.file(".mcp.json"), one.substr(0, one.size() - 1)); // saved half-way
    const auto lines = session->mcp_status();
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].contains("SERVER-ONE"));
    CHECK(lines[1].starts_with("config: "));
    CHECK(lines[1].contains("not JSON"));
}
