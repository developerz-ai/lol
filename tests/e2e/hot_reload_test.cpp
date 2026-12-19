// Hot reload (docs/idea/08 § When a change takes effect): what lol loaded at start is read again
// when it changes on disk, at the point each source takes effect. The Session as the REPL opens it.
#include "lol/app/session.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/live_session.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::e2e;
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

TEST_CASE("hot reload: CLAUDE.md edited between runs is in the next system prompt, not before",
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

TEST_CASE("hot reload: .mcp.json written during a run is reconciled at main's next step",
          "[app][e2e]") {
    const auto mcp = std::format(R"({{"mcpServers":{{"fake":{{"command":"{}"}}}}}})",
                                 std::string_view{LOL_E2E_FAKE_MCP});
    const Rig r({{writes("w", ".mcp.json", mcp)},
                 {Call{"m", "mcp", R"({"action":"call","server":"fake","tool":"ping"})"}},
                 {report("pinged")}});
    const auto session = open_session(r.repo.root());
    REQUIRE(session->run_line("ping it").exit == app::Exit::done);
    const auto sent = sent_tool_result(r.provider->requests(), "m").value_or(SentToolResult{});
    INFO(sent.text);
    CHECK_FALSE(sent.is_error);
    CHECK(sent.text.contains("pong"));
}

TEST_CASE("hot reload: config.toml swaps a provider at the next run; a broken one changes nothing",
          "[app][e2e]") {
    ScriptedModel model("claude-e2e-1");
    model.main({{report("first")}, {report("second")}, {report("third")}})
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

    write(config, "[alt\nurl = ");
    const auto on_b = main_requests(*b).size();
    REQUIRE(session->run_line("third").exit == app::Exit::done);
    CHECK(main_requests(*b).size() > on_b); // the config in use goes on
    CHECK(notices.with("lol goes on with the config it read before") == 1);
    INFO(model.misses_text());
    CHECK(model.misses().empty());
}
