// `lol -p` end to end: the real binary, a fixture repo, a recorded provider on 127.0.0.1.
#include "lol/os/fd.hpp"
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"

#include "../support/platform.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/gate.hpp"
#include "support/held_git.hpp"
#include "support/lol.hpp"
#include "support/procs.hpp"
#include "support/scripted_model.hpp"
#include <fcntl.h>
#include <unistd.h>

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::e2e;

namespace {

constexpr auto kModel = "claude-e2e-1";

// The fix-the-adder run: read, edit, run the gate, report.
ScriptedModel fix_calc_script() {
    ScriptedModel model{kModel};
    model.main({
        {Call{"t0", "done_when", R"({"items":["./test.sh exits 0"]})"}},
        {Say{"Reading the adder."}, Call{"t1", "read", R"({"path":"calc.sh"})"}},
        {Call{
            "t2",
            "edit",
            R"j({"path":"calc.sh","edits":[{"old":"echo $(($1 - $2))","new":"echo $(($1 + $2))"}]})j"}},
        {Call{"t3", "bash", R"({"command":"./test.sh"})"}},
        {Say{"Changed: calc.sh adds instead of subtracting.\n"
             "Verified: ./test.sh exit 0.\nDeferred: nothing.\nNext: nothing."}},
    });
    model.judge({ScriptedModel::met()});
    return model;
}

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;
};

Rig rig(ScriptedModel model, std::string_view fixture = "calc") {
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create(fixture, {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    return Rig{.model = std::move(model),
               .provider = std::move(*provider),
               .repo = std::move(*repo),
               .world = LolWorld{url}};
}

bool any_request_contains(const FakeProvider& provider, std::string_view needle) {
    for (const auto& r : provider.requests()) {
        if (r.body.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("e2e: lol -p with no provider says how to set one up and exits 2", "[e2e]") {
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{"http://127.0.0.1:9"};
    auto env = world.env();
    std::erase_if(env, [](const std::string& kv) { return kv.starts_with("ANTHROPIC_"); });
    auto child = Child::spawn(SpawnOptions{.argv = {lol_binary().string(), "-p", "hi"},
                                           .cwd = repo->root(),
                                           .env = env,
                                           .stdin_data = {},
                                           .pty = false,
                                           .pty_cols = 100,
                                           .pty_rows = 30});
    REQUIRE(child.has_value());
    const auto exit = child->wait(std::chrono::seconds{30});
    REQUIRE(exit.has_value());
    INFO(child->err());
    CHECK(exit.value_or(Exit{}).code == 2); // Exit{} is -1: fails when missing
    CHECK(child->err().contains("lol init"));
}

TEST_CASE("e2e: lol models into a pipe closed early ends quietly, long list or short", "[e2e]") {
    for (const int extra : {300, 0}) { // past stdio's buffer, and one flush at the end
        INFO("models listed: " << extra + 1);
        auto model = fix_calc_script();
        for (int i = 0; i < extra; ++i) {
            model.also_lists(std::format("claude-e2e-listed-{}", i));
        }
        auto r = rig(std::move(model));
        // stdout is a pipe whose reader is gone before lol starts: lol ignores SIGPIPE, so its
        // writes fail.
        const auto result = run_capture({"bash",
                                         "-c",
                                         "exec 3>&1; exec 1> >(true); sleep 0.5; \"$0\" models "
                                         "2>err.txt; echo \"status=$?\" >&3; cat err.txt >&3",
                                         lol_binary().string()},
                                        r.repo.root(),
                                        r.world.env());
        REQUIRE(result.has_value());
        INFO(show(*result));
        CHECK(result->out.starts_with("status=141\n"));
        CHECK_FALSE(result->out.contains("terminate"));
    }
}

TEST_CASE("e2e: lol models onto a full disk exits 1 and says so, long list or short", "[e2e]") {
    for (const int extra : {300, 0}) { // a write fails mid-list, or only the last flush does
        INFO("models listed: " << extra + 1);
        auto model = fix_calc_script();
        for (int i = 0; i < extra; ++i) {
            model.also_lists(std::format("claude-e2e-listed-{}", i));
        }
        auto r = rig(std::move(model));
        const auto result = run_capture({"bash",
                                         "-c",
                                         std::format("\"$0\" models 1{} 2>err.txt; "
                                                     "echo \"status=$?\"; cat err.txt",
                                                     lol::test::kFullDisk),
                                         lol_binary().string()},
                                        r.repo.root(),
                                        r.world.env());
        REQUIRE(result.has_value());
        INFO(show(*result));
        CHECK(result->out.starts_with("status=1\n"));
        CHECK(result->out.contains("lol: "));
        CHECK_FALSE(result->out.contains("terminate"));
    }
}

TEST_CASE("e2e: a broken .mcp.json is named on stderr with where it breaks", "[e2e]") {
    auto r = rig(fix_calc_script());
    {
        std::ofstream f(r.repo.root() / ".mcp.json");
        f << "{\n  \"mcpServers\": {\n    \"x\": { \"command\": \"echo\", }\n  }\n}\n";
    }
    const auto result = r.world.run(r.repo.root(), {"-p", "make ./test.sh pass"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0); // the rest of lol works on
    CHECK(result->err.contains("/.mcp.json:3:31: not JSON: "));
    {
        std::ofstream f(r.repo.root() / ".mcp.json");
        f << "{\"mcpServers\": {\"\\u001b]0;x\\u0007\": 1}}\n"; // a name that sets the title
    }
    const auto named = r.world.run(r.repo.root(), {"-p", "make ./test.sh pass"});
    REQUIRE(named.has_value());
    CHECK_FALSE(named->err.contains("\x1b]0;"));
}

TEST_CASE("e2e: rules that lol does not read are named on stderr", "[e2e]") {
    // Failure first: only the model heard of them, and the user believed that they were followed.
    auto r = rig(fix_calc_script());
    const auto& root = r.repo.root();
    std::ofstream{root.parent_path() / "shared.md"} << "---\nname: db\n---\nUse tabs.\n";
    const auto link = [&root](std::string_view to, std::string_view from) {
        std::filesystem::create_directories((root / from).parent_path());
        std::filesystem::remove(root / from);
        std::filesystem::create_symlink(to, root / from);
    };
    link("../shared.md", "CLAUDE.md");
    link("../../../shared.md", ".claude/agents/db.md");
    link("moved.md", "AGENTS.md"); // to nothing: these were not even listed
    link("moved.md", ".claude/agents/web.md");
    link("moved", ".claude/skills/deploy");
    link("moved", ".opencode"); // roles and skills are looked for in it
    std::ofstream{root / ".claude/agents/big.md"} << std::string(600'000, 'x');
    // A second name for a file that is read is no loss, and nothing is said of it.
    std::ofstream{root / "QWEN.md"} << "Use spaces.\n";
    link("QWEN.md", "GEMINI.md");
    const auto result = r.world.run(root, {"-p", "make ./test.sh pass"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    const auto said_of = [&result](std::string_view file) {
        std::istringstream lines{result->err};
        for (std::string line; std::getline(lines, line);) {
            if (line.contains(file)) {
                return line;
            }
        }
        return std::string{};
    };
    for (const std::string_view file : {"/CLAUDE.md: ", "/.claude/agents/db.md: "}) {
        INFO(file);
        CHECK(said_of(file).contains("resolves outside "));
        CHECK(said_of(file).ends_with("Nothing in it is followed: put the file itself there"));
    }
    for (const std::string_view file :
         {"/AGENTS.md: ", "/.claude/agents/web.md: ", "/.claude/skills/deploy: "}) {
        INFO(file);
        CHECK(said_of(file).ends_with("links to a path that is not there; not loaded. Nothing in "
                                      "it is followed: correct the link"));
    }
    CHECK(said_of("/.claude/agents/big.md: ").contains("too large: "));
    CHECK(said_of("/.claude/agents/big.md: ")
              .ends_with("Nothing in it is followed: make it smaller"));
    const auto opencode = result->err.find("/.opencode: ");
    CHECK(opencode != std::string::npos);
    CHECK(result->err.find("/.opencode: ", opencode + 1) == std::string::npos); // said once
    CHECK(said_of("GEMINI.md").empty());
    CHECK(said_of("QWEN.md").empty());
    // Not every request has rules: some have no body, and a judge gets none.
    std::size_t with_rules = 0;
    for (const auto& request : r.provider->requests()) {
        const auto at = request.body.find("Use spaces.");
        if (at == std::string::npos) {
            continue;
        }
        ++with_rules;
        CHECK(request.body.find("Use spaces.", at + 1) ==
              std::string::npos); // once, under two names
    }
    CHECK(with_rules > 0);
}

TEST_CASE("e2e: lol -p fixes a fixture repo, runs its test and exits 0", "[e2e]") {
    auto r = rig(fix_calc_script());
    const auto result = r.world.run(r.repo.root(), {"-p", "make ./test.sh pass"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    INFO(r.model.misses_text());
    INFO("script misses: " << r.model.misses().size());
    CHECK(r.model.misses().empty());
    CHECK(result->exit.code == 0);

    const auto gate = r.repo.run({"./test.sh"});
    REQUIRE(gate.has_value());
    CHECK(gate->exit.code == 0);
    // The model saw its gate pass: the tool result went back in the next request.
    CHECK(any_request_contains(*r.provider, "exit=0"));
    CHECK(r.model.judge_calls() >= 1);
    CHECK(result->out.contains("Verified: ./test.sh exit 0."));
}

TEST_CASE("e2e: lol -p --json streams the contract events", "[e2e]") {
    auto r = rig(fix_calc_script());
    const auto result = r.world.run(r.repo.root(), {"-p", "--json", "make ./test.sh pass"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    INFO(r.model.misses_text());
    CHECK(result->exit.code == 0);

    const std::set<std::string> known{"session",
                                      "text",
                                      "tool",
                                      "tool_result",
                                      "agent",
                                      "usage",
                                      "status",
                                      "pulse",
                                      "judge",
                                      "park",
                                      "notice",
                                      "done"};
    std::vector<boost::json::object> events;
    std::istringstream lines(result->out);
    for (std::string line; std::getline(lines, line);) {
        boost::system::error_code ec;
        auto v = boost::json::parse(line, ec);
        INFO(line);
        REQUIRE(!ec);
        REQUIRE(v.is_object());
        REQUIRE(v.as_object().contains("t"));
        CHECK(known.contains(std::string{v.as_object().at("t").as_string()}));
        events.push_back(v.as_object());
    }
    REQUIRE(events.size() >= 3);
    CHECK(events.front().at("t").as_string() == "session");
    CHECK(events.front().at("models").as_object().contains("main"));
    CHECK(events.back().at("t").as_string() == "done");
    CHECK(events.back().at("exit").as_int64() == 0);

    bool bash_ok = false;
    bool met = false;
    int main_usage = 0;
    for (const auto& e : events) {
        const auto t = e.at("t").as_string();
        if (t == "usage" && e.at("agent").as_string() == "main") {
            // Each scripted reply reports 120 in / 42 out (support/anthropic_sse.cpp); the e2e
            // model has no price, so its cost is null, never a fake 0.
            INFO(boost::json::serialize(e));
            CHECK(e.at("in").as_int64() == 120);
            CHECK(e.at("out").as_int64() == 42);
            CHECK(e.at("cache_read").as_int64() == 0);
            CHECK(std::string_view{e.at("model").as_string()}.ends_with(kModel));
            CHECK(e.at("cost_usd").is_null());
            ++main_usage;
        }
        if (t == "tool_result" && e.at("ok").as_bool() &&
            std::string_view{e.at("summary").as_string()}.starts_with("exit=0")) {
            bash_ok = true;
        }
        if (t == "judge" && e.at("verdict").as_string() == "met") {
            met = true;
        }
    }
    CHECK(bash_ok);
    CHECK(met);
    CHECK(main_usage >= 2); // one per model reply of the main agent
}

TEST_CASE("e2e: piped stdin reaches the model as a <stdin> block", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"Read it.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto result =
        r.world.run(r.repo.root(), {"-p", "summarise this"}, "diff --git a/x b/x\n+hello-stdin\n");
    REQUIRE(result.has_value());
    INFO(show(*result));
    INFO(r.model.misses_text());
    CHECK(result->exit.code == 0);
    CHECK(any_request_contains(
        *r.provider, R"(summarise this\n\n<stdin>\ndiff --git a/x b/x\n+hello-stdin\n</stdin>)"));
    CHECK_FALSE(result->err.contains("waiting for stdin")); // only a slow one is worth a line
}

TEST_CASE("e2e: lol -p says that it waits for stdin, and still reads a slow producer", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"Read it.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto result =
        run_capture({"/bin/sh",
                     "-c",
                     // The producer writes once lol said that it waits, or gives up after 60 s.
                     R"(told=$(mktemp); trap 'cat "$told" >&2; rm -f "$told"' EXIT; )"
                     R"((i=0; until grep -q 'waiting for stdin' "$told" || [ $i -ge 600 ]; )"
                     R"(do i=$((i+1)); sleep 0.1; done; [ $i -lt 600 ] && echo late-text) | )"
                     R"("$0" -p --json 'summarise this' 2>"$told")",
                     lol_binary().string()},
                    r.repo.root(),
                    r.world.env());
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    const auto told = result->err.find("waiting for stdin");
    REQUIRE(told != std::string::npos);
    CHECK(result->err.contains("</dev/null"));
    CHECK(result->err.find("waiting for stdin", told + 1) == std::string::npos); // once
    CHECK_FALSE(result->out.contains("waiting for stdin"));
    CHECK(any_request_contains(*r.provider, R"(<stdin>\nlate-text\n</stdin>)"));
}

TEST_CASE("e2e: --max-turns stops a run that is not done with exit 3", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({
        {Call{"t0", "bash", R"({"command":"true"})"}},
        {Call{"t1", "bash", R"({"command":"true"})"}},
        {Call{"t2", "bash", R"({"command":"true"})"}},
    });
    model.judge({ScriptedModel::not_met("keep going")});
    auto r = rig(std::move(model));
    const auto result = r.world.run(r.repo.root(), {"-p", "--max-turns", "1", "loop"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    INFO(r.model.misses_text());
    CHECK(result->exit.code == 3);
    // The session list shows why it stopped, once.
    auto db = lol::store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    const auto root = r.repo.root().string();
    const auto latest = lol::store::sessions::latest(*db, lol::store::scope_of(root, root), 1);
    REQUIRE(latest.has_value());
    REQUIRE(latest->size() == 1);
    CHECK(latest->front().status == "stopped: --max-turns 1 reached");
}

TEST_CASE("e2e: scratch under tmp/lol/ leaves git status empty", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({
        {Call{
            "s1", "bash", R"({"command":"mkdir -p tmp/lol && echo note > tmp/lol/scratch.txt"})"}},
        {Say{"Wrote a scratch note.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
             "nothing.\nNext: nothing."}},
    });
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto result = r.world.run(r.repo.root(), {"-p", "keep a scratch note"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    INFO(r.model.misses_text());
    CHECK(result->exit.code == 0);
    CHECK(std::filesystem::exists(r.repo.root() / "tmp" / "lol" / "scratch.txt"));
    const auto status = r.repo.git({"status", "--porcelain"});
    REQUIRE(status.has_value());
    CHECK(status->empty());
}

TEST_CASE("e2e: a report that cannot be written is not a success", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"short\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto result = run_capture(
        {"sh", "-c", std::format(R"("$0" -p hi 1{})", lol::test::kFullDisk), lol_binary().string()},
        r.repo.root(),
        r.world.env());
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 1);
    CHECK(result->err.contains("could not be written"));
}

TEST_CASE("e2e: a [fallback] row that cannot be used is said at the start", "[e2e]") {
    // Failure first: only the log said so, and the outage found no model to stand in.
    auto r = rig(
        ScriptedModel{kModel}
            .main({{Say{"Nothing to do.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                        "nothing.\nNext: nothing."}}})
            .judge({ScriptedModel::met()}));
    std::filesystem::create_directories(r.world.home() / ".lol");
    std::ofstream(r.world.home() / ".lol" / "config.toml")
        << "[work.router]\nurl = \"http://127.0.0.1:9\"\n\n[fallback]\n\"anthropic/" << kModel
        << "\" = [\"work.router/glm-5.4\"]\n";
    for (const bool json : {false, true}) {
        INFO("json " << json);
        std::vector<std::string> args{"-m", std::format("env.anthropic/{}", kModel), "-p", "GOAL"};
        if (json) {
            args.emplace_back("--json");
        }
        const auto ran = r.world.run(r.repo.root(), args);
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        CHECK(ran->exit.code == 0);
        CHECK(ran->err.contains("lol: [fallback] left out: work.router/glm-5.4 cannot stand in for "
                                "env.anthropic/claude-e2e-1: another profile"));
    }
}

TEST_CASE("e2e: lol models lists every model and shuts its connections down", "[e2e]") {
    ScriptedModel model{kModel};
    model.also_lists("claude-e2e-2");
    auto r = rig(std::move(model));
    const auto result = r.world.run(r.repo.root(), {"models"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0); // a sanitizer report would make it fail
    CHECK(result->out.contains("env.anthropic/claude-e2e-1\n"));
    CHECK(result->out.contains("env.anthropic/claude-e2e-2\n"));
}

TEST_CASE("e2e: lol models shows on a terminal what each model costs, and a pipe the names alone",
          "[e2e]") {
    // Failure first: --max-cost sent people here for a model with a price, and there was none.
    ScriptedModel model{kModel};
    model.also_lists("claude-e2e-two-longer").priced(10);
    auto r = rig(std::move(model));
    auto lol = r.world.start(r.repo.root(), {"models"}, /*pty=*/true);
    REQUIRE(lol.has_value());
    const auto exit = lol->wait(std::chrono::seconds{30});
    INFO(lol->out());
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);
    CHECK(lol->out().contains("env.anthropic/claude-e2e-1            $10 / $10\r\n"));
    CHECK(lol->out().contains("env.anthropic/claude-e2e-two-longer   $10 / $10\r\n"));
    CHECK(lol->out().contains("2 models, updated just now · $ in / out per M"));

    const auto piped = r.world.run(r.repo.root(), {"models"}); // what a script reads
    REQUIRE(piped.has_value());
    CHECK(piped->out == "env.anthropic/claude-e2e-1\nenv.anthropic/claude-e2e-two-longer\n");
}

TEST_CASE("e2e: lol use names the profiles and makes one the default", "[e2e]") {
    auto r = rig(ScriptedModel{kModel});
    const auto use = [&r](std::vector<std::string> args) {
        args.insert(args.begin(), "use");
        const auto result = r.world.run(r.repo.root(), args);
        REQUIRE(result.has_value());
        return std::format("{} {}{}", result->exit.code, result->out, result->err);
    };
    CHECK(use({"work"}) == "2 lol: no profile work: there are env\nfix: lol use\n");
    CHECK(use({}) == "0 env is the only profile: its strongest coding model\n");
    CHECK(use({"env"}) == "0 using env: env.anthropic/claude-e2e-1\n");
    CHECK(use({}) == "0 env is the only profile: env.anthropic/claude-e2e-1\n");
}

TEST_CASE("e2e: the provider key never reaches lol.db, whoever wrote it", "[e2e]") {
    const std::string key = "e2e-not-a-real-key"; // LolWorld's ANTHROPIC_API_KEY
    ScriptedModel model{kModel};
    model.main({
        {Call{"t0", "bash", std::format(R"({{"command":"echo MARK-ARG {}"}})", key)}},
        {Say{"it is " + key +
             "\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
             "nothing.\nNext: nothing."}},
    });
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto result = r.world.run(r.repo.root(), {"-p", "MARK-PROMPT " + key});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    CHECK_FALSE(result->out.contains(key));
    std::string stored;
    for (const auto* name : {"lol.db", "lol.db-wal"}) {
        std::ifstream in(r.world.home() / ".lol" / name, std::ios::binary);
        stored.append(std::istreambuf_iterator<char>(in), {});
    }
    CHECK(stored.contains("MARK-PROMPT"));
    CHECK(stored.contains("MARK-ARG"));
    CHECK_FALSE(stored.contains(key));
}

TEST_CASE("e2e: the search key is redacted like a provider's, and `done` ends --json", "[e2e]") {
    const std::string key = "brave-search-key-value";
    ScriptedModel model{kModel};
    const ScriptedModel::Turn report{Say{"it is " + key +
                                         "\nChanged: nothing.\nVerified: nothing to run."
                                         "\nDeferred: nothing.\nNext: nothing."}};
    model.main({
        {Call{"t0", "task", R"({"prompt":"SLOW-WORKER wait","background":true})"}},
        {Call{"t1", "bash", std::format(R"({{"command":"echo MARK-ARG {}"}})", key)}},
        report, // the worker still runs: it holds the run, and its news gets one more turn
        report,
    });
    const TempDir gates{"gate"};
    const Gate gate{gates.path(), "worker"};
    model.agent("SLOW-WORKER", {{Call{"w0", "bash", gate.bash()}}, {Say{"Status: done"}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    std::filesystem::create_directories(r.world.home() / ".lol");
    const auto config = r.world.home() / ".lol" / "config.toml";
    std::ofstream(config) << "[search]\nbrave = \"" << key << "\"\n";
    std::filesystem::permissions(
        config, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    auto lol = r.world.start(r.repo.root(), {"-p", "--json", "MARK-PROMPT"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    REQUIRE(lol->read_until(std::chrono::seconds{60}, [&] {
        return std::filesystem::exists(gate.reached()) && r.model.main_served() >= 3;
    }));
    gate.open(); // main has said its report by now
    const auto exit = lol->wait(std::chrono::seconds{60});
    const auto& out = lol->out();
    INFO(out << lol->err());
    INFO(r.model.misses_text());
    REQUIRE(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
    CHECK(out.contains("MARK-ARG «redacted»"));
    CHECK_FALSE(out.contains(key));
    CHECK(out.contains(R"("role":"worker")"));
    const auto last = out.substr(out.rfind('\n', out.size() - 2) + 1);
    CHECK(last.contains(R"("t":"done")"));
    std::ifstream in(r.world.home() / ".lol" / "lol.db", std::ios::binary);
    const std::string stored{std::istreambuf_iterator<char>(in), {}};
    CHECK_FALSE(stored.contains(key));
}

TEST_CASE("e2e: a key of a provider that is not in use is redacted too, however late it comes",
          "[e2e]") {
    // Of each kind: as it stands in config.toml, from a variable, and from a command that takes its
    // time. The agent reads all of them in a file of the repo.
    const std::vector<std::string> keys{
        "KEY-LITERAL-1234567", "KEY-VARIABLE-1234567", "KEY-COMMAND-1234567"};
    const auto all = keys.at(0) + " " + keys.at(1) + " " + keys.at(2);
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "read", R"({"path":"notes.txt"})"}},
                {Call{"t1", "bash", R"({"command":"cat notes.txt"})"}},
                {Say{"they are " + all +
                     "\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\n"
                     "Next: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    std::ofstream(r.repo.root() / "notes.txt") << "MARK-FILE " << all << "\n";
    r.world.set("OTHER_KEY=" + keys.at(1));
    std::filesystem::create_directories(r.world.home() / ".lol");
    std::ofstream(r.world.home() / ".lol" / "config.toml")
        << std::format("[a.router]\nurl = \"{0}\"\nkey = \"{1}\"\n[b.router]\nurl = \"{0}\"\nkey = "
                       "\"$OTHER_KEY\"\n"
                       "[c.router]\nurl = \"{0}\"\nkey = \"!sleep 3; echo {2}\"\n",
                       r.provider->base_url(),
                       keys.at(0),
                       keys.at(2));
    const auto ran =
        r.world.run(r.repo.root(),
                    {"-m", "env.anthropic/" + std::string{kModel}, "-p", "--json", "MARK-PROMPT"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    CHECK(ran->err.contains("lol: waiting for the key of c.router: its command in "));
    std::string stored;
    for (const auto* name : {"lol.db", "lol.db-wal"}) {
        std::ifstream in(r.world.home() / ".lol" / name, std::ios::binary);
        stored.append(std::istreambuf_iterator<char>(in), {});
    }
    for (const auto& key : keys) {
        INFO(key);
        CHECK_FALSE(ran->out.contains(key));
        CHECK_FALSE(ran->err.contains(key));
        CHECK_FALSE(stored.contains(key));
    }
    CHECK(stored.contains("MARK-FILE «redacted» «redacted» «redacted»"));
}

TEST_CASE("e2e: --max-cost on a model with no known price refuses to start", "[e2e]") {
    ScriptedModel model{kModel}; // its /models list carries no pricing
    auto r = rig(std::move(model));
    const auto result = r.world.run(r.repo.root(), {"-p", "anything", "--max-cost", "1"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 2);
    CHECK(result->err.contains("--max-cost needs a priced model"));
    CHECK(result->err.contains("--max-turns"));
    CHECK(r.provider->requests().size() < 5); // listing only: no model turn ran
    for (const auto& req : r.provider->requests()) {
        CHECK(req.method == "GET");
    }
}

namespace {

// A `gh` that says it is logged in, first on PATH: forge tools need gh auth, never the network.
std::filesystem::path fake_gh(const std::filesystem::path& home) {
    const auto bin = home / "fake-bin";
    std::filesystem::create_directories(bin);
    const auto gh = bin / "gh";
    // `auth status` would ask GitHub on every start: only the local `auth token` answers.
    std::ofstream(gh) << "#!/bin/sh\n[ \"$1 $2\" = 'auth token' ] && echo not-a-token\n";
    std::filesystem::permissions(gh, std::filesystem::perms::owner_all);
    return bin;
}

bool first_request_lists(const FakeProvider& provider, std::string_view tool) {
    for (const auto& r : provider.requests()) {
        if (r.method == "POST") {
            return r.body.contains(std::format(R"("name":"{}")", tool));
        }
    }
    return false;
}

} // namespace

TEST_CASE("e2e: forge tools stay off without a GitHub remote", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"Nothing to do.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    r.world.path_first(fake_gh(r.world.home()));
    const auto result = r.world.run(r.repo.root(), {"-p", "look around"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    CHECK(first_request_lists(*r.provider, "bash"));
    CHECK_FALSE(first_request_lists(*r.provider, "pr"));
    CHECK_FALSE(first_request_lists(*r.provider, "pr_write"));
}

TEST_CASE("e2e: forge tools are offered with a GitHub remote and gh logged in", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"Nothing to do.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    REQUIRE(r.repo.git({"remote", "add", "origin", "https://github.com/example/calc.git"}));
    r.world.path_first(fake_gh(r.world.home()));
    const auto result = r.world.run(r.repo.root(), {"-p", "look around"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    for (const auto* tool : {"pr", "pr_write"}) {
        INFO(tool);
        CHECK(first_request_lists(*r.provider, tool));
    }
}

TEST_CASE("e2e: --json usage has the cost when the provider lists a price, for an exact -m too",
          "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"Nothing to do.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    const auto provider =
        FakeProvider::start([answer = model.responder()](const HttpRequest& request) {
            if (request.method == "GET") {
                return HttpResponse{
                    .status = 200,
                    .content_type = "application/json",
                    .body = R"({"data":[{"type":"model","id":"claude-e2e-1","pricing":)"
                            R"({"prompt":"0.00001","completion":"0.00005"}}],"has_more":false})",
                    .event_gap = {}};
            }
            return answer(request);
        });
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto ran = world.run(repo->root(),
                               {"--json", "-m", "env.anthropic/claude-e2e-1", "-p", "look around"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    REQUIRE(ran->exit.code == 0);
    std::vector<std::string> priced; // who spent it
    std::istringstream lines(ran->out);
    for (std::string line; std::getline(lines, line);) {
        const auto event = boost::json::parse(line).as_object();
        if (event.at("t").as_string() != "usage") {
            continue;
        }
        INFO(line);
        CHECK(event.at("model").as_string() == "env.anthropic/claude-e2e-1");
        REQUIRE(event.at("cost_usd").is_double());
        // 120 in at $10 and 42 out at $50 a million (support/anthropic_sse.cpp).
        CHECK(std::abs(event.at("cost_usd").as_double() - 0.0033) < 1e-9);
        priced.emplace_back(event.at("agent").as_string());
    }
    CHECK(priced == std::vector<std::string>{"main", "judge"});
}

TEST_CASE("e2e: the --json usage events add up to what the run spent, the judge's too", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t0", "bash", R"({"command":"true"})"}},
                {Say{"Ran it.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    model.priced(10).cached(1000); // a price lol has to estimate: none is listed for the cache
    const auto r = rig(std::move(model));
    const auto ran = r.world.run(r.repo.root(), {"-p", "--json", "run one command"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    REQUIRE(ran->exit.code == 0);

    double cost = 0;
    std::int64_t tokens = 0;
    std::map<std::string, int> replies; // by who spent it
    boost::json::object status;
    std::istringstream lines(ran->out);
    for (std::string line; std::getline(lines, line);) {
        const auto event = boost::json::parse(line).as_object();
        if (event.at("t").as_string() == "status") {
            status = event;
        }
        if (event.at("t").as_string() != "usage") {
            continue;
        }
        REQUIRE(event.at("cost_usd").is_double());
        cost += event.at("cost_usd").as_double();
        for (const auto* kind : {"in", "out", "cache_read", "cache_write"}) {
            tokens += event.at(kind).as_int64();
        }
        CHECK(event.at("cost_estimated").as_bool());
        CHECK(event.at("model").as_string() == "env.anthropic/claude-e2e-1");
        ++replies[std::string{event.at("agent").as_string()}];
    }
    CHECK(replies == std::map<std::string, int>{{"main", 2}, {"judge", 1}});
    CHECK(status.at("tokens").as_int64() == tokens);
    CHECK(std::abs(status.at("cost_usd").as_double() - cost) < 1e-9);
}

TEST_CASE("e2e: --max-cost counts cached tokens whose price the provider does not list", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({
        {Call{"t0", "bash", R"({"command":"echo one"})"}},
        {Say{"Ran past the cap.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
             "nothing.\nNext: nothing."}},
    });
    model.judge({ScriptedModel::met()});
    const auto provider =
        FakeProvider::start([answer = model.responder()](const HttpRequest& request) {
            if (request.method == "GET") { // $100 a million in, no cache price
                return HttpResponse{
                    .status = 200,
                    .content_type = "application/json",
                    .body = R"({"data":[{"type":"model","id":"claude-e2e-1","pricing":)"
                            R"({"prompt":"0.0001","completion":"0.0005"}}],"has_more":false})",
                    .event_gap = {}};
            }
            auto reply = answer(request);
            const std::string_view in = R"("input_tokens":120,)";
            if (const auto at = reply.body.find(in); at != std::string::npos) {
                reply.body.insert(at + in.size(), R"("cache_read_input_tokens":20000,)"); // ≤ $2
            }
            return reply;
        });
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto ran =
        world.run(repo->root(), {"--json", "--max-cost", "0.5", "-p", "run one command"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 3);
    CHECK_FALSE(ran->out.contains("Ran past the cap"));
}

namespace {

// A script called `name`, first on PATH: `body` runs before the real program of that name, if the
// machine has one.
void shadow(Rig& r, std::string_view name, std::string_view body) {
    const auto bin = r.world.home() / "shadow-bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / name) << "#!/bin/sh\n"
                              << body << "\nPATH=${PATH#*:} exec " << name << " \"$@\"\n";
    std::filesystem::permissions(bin / name, std::filesystem::perms::owner_all);
    r.world.path_first(bin);
}

// The time since `file` was written: how long ago a shadowed program started to hang.
std::chrono::duration<double> age(const std::filesystem::path& file) {
    return std::filesystem::file_time_type::clock::now() - std::filesystem::last_write_time(file);
}

// Under the 10 s after which a start gives up on one git or gh call by itself.
constexpr std::chrono::seconds kPrompt{7};

bool appears(const std::filesystem::path& file) {
    return within(std::chrono::seconds{60}, [&file] { return std::filesystem::exists(file); });
}

ScriptedModel idle_script() {
    ScriptedModel model{kModel};
    model.main({{Say{"Nothing to do.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    return model;
}

} // namespace

TEST_CASE("e2e: a git that hangs costs the first request its answer, not the start",
          "[e2e][slow]") {
    auto r = rig(idle_script());
    shadow(r, "git", "case \"$*\" in *--porcelain=v2*) exec sleep 30;; esac");
    r.world.set("LOL_TEST_PROBE_S=1"); // the git limit, 10 s in use
    const auto start = std::chrono::steady_clock::now();
    const auto ran = r.world.run(r.repo.root(), {"-p", "look around"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds{20});
    CHECK(any_request_contains(*r.provider, "unknown (git status:"));
}

TEST_CASE("e2e: the git calls a start needs run side by side", "[e2e]") {
    auto r = rig(idle_script());
    const auto met = r.world.home() / "met";
    std::filesystem::create_directories(met);
    // Each waits until all three run. One after another, the first would wait alone and say so.
    shadow(r,
           "git",
           std::format(R"(case "$*" in
*--porcelain=v2*) me=status ;;
"remote get-url origin") me=remote ;;
*"--verify -q HEAD"*) me=head ;;
*) me= ;;
esac
if [ -n "$me" ]; then
  dir='{0}'; touch "$dir/$me"; n=0
  until [ -e "$dir/status" ] && [ -e "$dir/remote" ] && [ -e "$dir/head" ]; do
    n=$((n + 1))
    if [ $n -gt 160 ]; then touch "$dir/$me-alone"; break; fi
    sleep 0.05
  done
fi)",
                       met.string()));
    const auto ran = r.world.run(r.repo.root(), {"-p", "look around"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    std::set<std::string> seen;
    for (const auto& entry : std::filesystem::directory_iterator(met)) {
        seen.insert(entry.path().filename().string());
    }
    CHECK(seen == std::set<std::string>{"head", "remote", "status"});
}

TEST_CASE("e2e: a setup error does not wait for a git or gh that hangs", "[e2e]") {
    std::string hung;
    SECTION("git") {
        hung = "git";
    }
    SECTION("gh") {
        hung = "gh";
    }
    INFO(hung);
    const TempDir marks{"lol-e2e-marks"};
    const auto hanging = marks.path() / "hanging";
    auto model = idle_script();
    // The model list, and with it the refusal, comes only once the program hangs.
    auto provider =
        FakeProvider::start([answer = model.responder(), hanging](const HttpRequest& request) {
            return appears(hanging) ? answer(request)
                                    : HttpResponse{.status = 500, .body = "nothing hung"};
        });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    REQUIRE(repo->git({"remote", "add", "origin", "https://github.com/example/calc.git"}));
    const auto url = (*provider)->base_url();
    Rig r{.model = std::move(model),
          .provider = std::move(*provider),
          .repo = std::move(*repo),
          .world = LolWorld{url}};
    shadow(r, hung, std::format("touch '{}'; exec sleep 30", hanging.string()));

    const auto ran = r.world.run(r.repo.root(), {"-m", "no-such-model", "-p", "hi"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    REQUIRE(std::filesystem::exists(hanging));
    CHECK(age(hanging) < kPrompt);
    CHECK(ran->exit.code == 2);
    CHECK(ran->err.contains("no-such-model"));
}

TEST_CASE("e2e: Ctrl-C ends a REPL whose start waits for a git that hangs, and that git", "[e2e]") {
    auto r = rig(idle_script());
    const auto hanging = r.world.home() / "hanging";
    shadow(r,
           "git",
           // Renamed into place: whoever sees the file can read the whole pid.
           std::format("case \"$*\" in *--porcelain=v2*) echo $$ > '{0}.new'; mv '{0}.new' '{0}'; "
                       "exec sleep 30;; esac",
                       hanging.string()));
    auto repl = r.world.start(r.repo.root(), {"-m", kModel}, true);
    REQUIRE(repl.has_value());
    REQUIRE(appears(hanging));
    // The prompt may stand by now: there it takes a second press within 2 s.
    std::optional<Exit> ended;
    for (int key = 0; key < 10 && !ended; ++key) {
        REQUIRE(repl->write("\x03"));
        ended = repl->wait(std::chrono::milliseconds{500});
    }
    REQUIRE(ended.has_value());
    CHECK(age(hanging) < kPrompt);
    pid_t git = 0;
    std::ifstream(hanging) >> git;
    REQUIRE(git > 0);
    // lol is gone: its process guard ends what it was still running.
    const auto alive = [git] {
        return std::ranges::any_of(
            list_processes(), [git](const ProcInfo& p) { return p.pid == git && p.state != 'Z'; });
    };
    while (alive() && age(hanging) < std::chrono::seconds{20}) {
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    CHECK_FALSE(alive());
}

namespace {

// A model whose context is full for main's first `refusals` requests, then sets a done-when and
// reports; the judge says met. With /autocompact off that ends the run, with its work left. Counts
// main's requests.
class FullModel {
public:
    explicit FullModel(int refusals) : state_(std::make_shared<State>()) {
        state_->refusals = refusals;
    }

    [[nodiscard]] Responder responder() const {
        return [state = state_](const HttpRequest& q) {
            const std::scoped_lock lock(state->mutex);
            const auto sse = [](const std::vector<Block>& blocks) {
                return HttpResponse{.status = 200,
                                    .content_type = "text/event-stream",
                                    .body = anthropic_sse(blocks, kModel)};
            };
            if (q.method == "GET") {
                const std::vector<std::string> ids{kModel};
                return HttpResponse{.body = models_json(ids)};
            }
            if (q.body.contains("You are the judge of an autonomous engineering run")) {
                return sse({Say{ScriptedModel::met()}});
            }
            if (q.body.contains("Write a progress pulse") ||
                q.body.contains("Summarise this session so an agent")) {
                return sse({Say{"## Goal\ng\n## Next step\ngo on"}});
            }
            if (state->main++ < state->refusals) {
                return HttpResponse{
                    .status = 400,
                    .body = R"({"type":"error","error":{"type":"invalid_request_error",)"
                            R"("message":"prompt is too long: 250000 tokens > 200000 maximum"}})"};
            }
            if (!q.body.contains(R"("tool_use_id":"d0")")) {
                return sse({Call{"d0", "done_when", R"({"items":["the answer is given"]})"}});
            }
            return sse({Say{"Changed: nothing.\nVerified: the answer.\nDeferred: nothing.\n"
                            "Next: nothing."}});
        };
    }

    [[nodiscard]] int main_requests() const {
        const std::scoped_lock lock(state_->mutex);
        return state_->main;
    }

private:
    struct State {
        std::mutex mutex;
        int refusals = 0;
        int main = 0;
    };

    std::shared_ptr<State> state_;
};

// `/autocompact off`, as an earlier lol of this world left it.
void never_compacts(const LolWorld& world) {
    std::filesystem::create_directories(world.home() / ".lol");
    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    REQUIRE(lol::store::kv::set(*db, "autocompact", "off").has_value());
}

// The daily maintenance is done for today: it asks git for the worktrees, too.
void maintained_today(const LolWorld& world) {
    std::filesystem::create_directories(world.home() / ".lol");
    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    REQUIRE(lol::store::kv::set(*db, "maintenance_at", std::to_string(now)).has_value());
}

} // namespace

TEST_CASE("e2e: lol -p that keeps failing gives up after 3 resumes with exit 1", "[e2e]") {
    const FullModel model{1000};
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    never_compacts(world);
    const auto result = world.run(repo->root(), {"-p", "answer it"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 1);
    CHECK(result->err.contains("resuming it (3 of 3)"));
    CHECK_FALSE(result->err.contains("(4 of 3)"));
    CHECK(model.main_requests() == 4); // each run asks once
}

TEST_CASE("e2e: lol -p resumes a failed run by itself and finishes it", "[e2e]") {
    const FullModel model{1};
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    never_compacts(world);
    const auto result = world.run(repo->root(), {"-p", "--json", "answer it"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    CHECK(result->err.contains("resuming it (1 of 3)"));
    CHECK_FALSE(result->err.contains("(2 of 3)"));
    CHECK(result->out.contains(R"("t":"done")"));
}

TEST_CASE("e2e: lol -p on a model that never gives one whole reply fails, and says how to go on",
          "[e2e]") {
    // Failure first: it ended as "Not proven", and what to run next ended in 'prove it'.
    const auto mains = std::make_shared<std::atomic<int>>(0);
    auto provider = FakeProvider::start([mains](const HttpRequest& q) {
        if (q.method == "GET") {
            const std::vector<std::string> ids{kModel};
            return HttpResponse{.body = models_json(ids)};
        }
        const bool judge = q.body.contains("You are the judge of an autonomous engineering run");
        const bool main = !judge && !q.body.contains("Write a progress pulse");
        const std::vector<Block> said{
            Say{judge ? ScriptedModel::met() : std::string{"A long answer that"}}};
        auto body = anthropic_sse(said, kModel);
        constexpr std::string_view kEnd = R"("stop_reason":"end_turn")";
        if (const auto at = body.find(kEnd); main && at != std::string::npos) {
            body.replace(at, kEnd.size(), R"("stop_reason":"max_tokens")");
        }
        *mains += main ? 1 : 0;
        return HttpResponse{
            .status = 200, .content_type = "text/event-stream", .body = std::move(body)};
    });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto result = world.run(repo->root(), {"-p", "answer it"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 2);
    CHECK((result->out + result->err).contains("the model's reply was cut at max_tokens"));
    CHECK_FALSE((result->out + result->err).contains("Not proven"));
    CHECK_FALSE(result->err.contains("prove it"));
    CHECK_FALSE(result->err.contains("resuming it"));
    CHECK(result->err.contains("lol -p --resume=id:"));
    CHECK(mains->load() == 6); // three, and three more on the ladder's word
}

TEST_CASE("e2e: Latin-1 on stdin is made UTF-8 and said, and lol -c goes on afterwards", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"Read it.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}},
                {Say{"Again.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto first = r.world.run(r.repo.root(), {"-p", "summarise this"}, "caf\xe9 au lait\n");
    REQUIRE(first.has_value());
    INFO(show(*first));
    INFO(r.model.misses_text());
    CHECK(first->exit.code == 0);
    CHECK(first->err.contains("stdin is not UTF-8"));
    CHECK((any_request_contains(*r.provider, "caf\xEF\xBF\xBD au lait") ||
           any_request_contains(*r.provider, R"(caf\ufffd au lait)")));
    const auto again = r.world.run(r.repo.root(), {"-c", "-p", "go on"});
    REQUIRE(again.has_value());
    INFO(show(*again));
    CHECK(again->exit.code == 0);
}

TEST_CASE("e2e: lol -p with an empty prompt and nothing piped says so on stderr", "[e2e]") {
    auto r = rig(fix_calc_script());
    for (const auto* prompt : {"", "  \n"}) {
        const auto result = r.world.run(r.repo.root(), {"-p", prompt});
        REQUIRE(result.has_value());
        INFO(show(*result));
        CHECK(result->exit.code == 2);
        CHECK(result->err.contains("the prompt is empty"));
        CHECK(result->out.empty());
    }
    CHECK(std::ranges::none_of(r.provider->requests(), [](const auto& req) {
        return req.body.contains("\"messages\"");
    })); // refused before any model call
}

TEST_CASE("e2e: a provider error ends lol -p on stderr, stdout stays empty", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"never reached"}}});
    model.refuses_once(0, "model-refusal-e2e: this request is not allowed");
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto result = r.world.run(r.repo.root(), {"-p", "say hello"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 2);
    CHECK(result->err.contains("model-refusal-e2e"));
    CHECK_FALSE(result->out.contains("model-refusal-e2e"));
}

TEST_CASE("e2e: lol -c from the repo root goes on in the subdirectory the session ran in",
          "[e2e]") {
    constexpr auto kDone =
        "ok\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: nothing.";
    ScriptedModel model{kModel};
    model.main(
        {{Say{kDone}}, {Call{"t1", "read", R"({"path":"note.txt"})"}}, {Say{kDone}}, {Say{kDone}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto deep = r.repo.root() / "sub" / "deep";
    std::filesystem::create_directories(deep);
    std::ofstream(deep / "note.txt") << "NOTE-IN-DEEP\n";
    const auto first = r.world.run(deep, {"-p", "look around"});
    REQUIRE(first.has_value());
    INFO(show(*first));
    REQUIRE(first->exit.code == 0);

    const auto again = r.world.run(r.repo.root(), {"-c", "-p", "read note.txt"});
    REQUIRE(again.has_value());
    INFO(show(*again));
    INFO(r.model.misses_text());
    CHECK(again->exit.code == 0);
    CHECK(any_request_contains(*r.provider, "NOTE-IN-DEEP"));
    CHECK_FALSE(any_request_contains(*r.provider, "The working directory was"));

    std::filesystem::remove_all(r.repo.root() / "sub");
    const auto gone = r.world.run(r.repo.root(), {"-c", "-p", "go on"});
    REQUIRE(gone.has_value());
    INFO(show(*gone));
    CHECK(gone->exit.code == 0);
    CHECK(any_request_contains(*r.provider, "The working directory was"));
}

TEST_CASE("e2e: lol -c does not follow a subdirectory that became a link out of the repo",
          "[e2e]") {
    constexpr auto kDone =
        "ok\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: nothing.";
    ScriptedModel model{kModel};
    model.main({{Say{kDone}}, {Call{"t1", "read", R"({"path":"note.txt"})"}}, {Say{kDone}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto deep = r.repo.root() / "sub" / "deep";
    std::filesystem::create_directories(deep);
    const auto first = r.world.run(deep, {"-p", "look around"});
    REQUIRE(first.has_value());
    INFO(show(*first));
    REQUIRE(first->exit.code == 0);

    // `sub` is now a link to another checkout, which has the same path inside it.
    const auto other = r.repo.root().parent_path() / "other-checkout";
    std::filesystem::create_directories(other / "deep");
    std::ofstream(other / "deep" / "note.txt") << "NOTE-ELSEWHERE\n";
    std::filesystem::remove_all(r.repo.root() / "sub");
    std::filesystem::create_directory_symlink(other, r.repo.root() / "sub");
    const auto again = r.world.run(r.repo.root(), {"-c", "-p", "read note.txt"});
    REQUIRE(again.has_value());
    INFO(show(*again));
    INFO(r.model.misses_text());
    CHECK(again->exit.code == 0);
    CHECK_FALSE(any_request_contains(*r.provider, "NOTE-ELSEWHERE"));
    CHECK(any_request_contains(*r.provider, "The working directory was"));
}

TEST_CASE("e2e: SIGTERM mid-tool ends lol -p --json with `done`, and lol -c goes on", "[e2e]") {
    constexpr auto kDone =
        "ok\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: nothing.";
    ScriptedModel model{kModel};
    model.main({{Call{"t1", "bash", R"({"command":"sleep 60"})"}}, {Say{kDone}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    auto child = r.world.start(r.repo.root(), {"-p", "--json", "wait a minute"}, false);
    REQUIRE(child.has_value());
    REQUIRE(child->wait_for_output(R"("t":"tool")", std::chrono::seconds{60}));
    child->signal(SIGTERM);
    const auto exit = child->wait(std::chrono::seconds{30});
    REQUIRE(exit.has_value());
    INFO(child->out());
    INFO(child->err());
    CHECK(exit.value_or(Exit{}).code == 1); // Exit{} is -1: fails when missing
    CHECK(child->out().contains(R"("t":"done")"));

    const auto again = r.world.run(r.repo.root(), {"-c", "-p", "go on"});
    REQUIRE(again.has_value());
    INFO(show(*again));
    INFO(r.model.misses_text());
    CHECK(again->exit.code == 0);
}

TEST_CASE("e2e: a lol -p that was started to ignore SIGHUP goes on when it comes", "[e2e]") {
    // Failure first: `nohup lol -p …` stopped with the terminal it was to outlive.
    ScriptedModel model{kModel};
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}},
                {Say{"LIVED-ON\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\n"
                     "Next: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const Gate here{r.repo.root(), "step"};
    // What nohup does, whose output would go to a file.
    auto child = Child::spawn({.argv = {"/bin/sh",
                                        "-c",
                                        "trap '' HUP; exec \"$0\" -p 'one step' </dev/null",
                                        lol_binary().string()},
                               .cwd = r.repo.root(),
                               .env = r.world.env(),
                               .stdin_data = {}});
    REQUIRE(child.has_value());
    REQUIRE(within(std::chrono::seconds{60},
                   [&here] { return std::filesystem::exists(here.reached()); }));
    child->signal(SIGHUP);
    here.open();
    const auto exit = child->wait(std::chrono::seconds{60});
    INFO(child->out());
    INFO(child->err());
    INFO(r.model.misses_text());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
    CHECK(child->out().starts_with("LIVED-ON"));
}

TEST_CASE("e2e: SIGTERM while lol looks where the work is, after the run was done, is no exit 0",
          "[e2e]") {
    const auto json = GENERATE(false, true);
    INFO(json);
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t1", "bash", R"({"command":"git worktree add -q .claude/worktrees/x -b feat/x"})"}},
         {Say{"ok\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\n"
              "Next: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    maintained_today(r.world);
    const HeldGit git{r.world, "worktree list"};
    std::vector<std::string> args{"-p", "open a worktree"};
    if (json) {
        args.emplace_back("--json");
    }
    auto child = r.world.start(r.repo.root(), args, false);
    REQUIRE(child.has_value());
    REQUIRE(child->read_until(std::chrono::seconds{60}, [&] { return git.held(); }));
    child->signal(SIGTERM);
    git.release();
    const auto exit = child->wait(std::chrono::seconds{30});
    REQUIRE(exit.has_value());
    INFO(child->out());
    INFO(child->err());
    CHECK(exit.value_or(Exit{}).code == 1);
    CHECK(child->err().contains("stopped by SIGTERM, after the run was done"));
    CHECK(child->out().contains("Changed: nothing.")); // the report still goes out
    CHECK(child->out().contains(R"("t":"done","exit":1)") == json);
}

TEST_CASE("e2e: a lol -p whose last event nobody got is not done for its link either", "[e2e]") {
    // Failure first: state.json said `done`, and lol exited with something else.
    ScriptedModel model{kModel};
    model.main(
        {{Call{"t1", "bash", R"({"command":"git worktree add -q .claude/worktrees/x -b feat/x"})"}},
         {Say{"ok\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\n"
              "Next: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    maintained_today(r.world);
    const HeldGit git{r.world, "worktree list"}; // after every event but `done`
    const auto link = r.world.home() / "link";
    r.world.set("LOL_LINK=" + link.string());
    std::array<int, 2> pipe{-1, -1};
    REQUIRE(::pipe(pipe.data()) == 0);
    lol::os::Fd reader{pipe[0]};
    lol::os::Fd writer{pipe[1]};
    REQUIRE(::fcntl(reader.get(), F_SETFD, FD_CLOEXEC) == 0);
    auto child = Child::spawn({.argv = {"/bin/sh",
                                        "-c",
                                        "exec \"$0\" -p --json go </dev/null >\"$1\"",
                                        lol_binary().string(),
                                        std::format("/dev/fd/{}", writer.get())},
                               .cwd = r.repo.root(),
                               .env = r.world.env(),
                               .stdin_data = {}});
    REQUIRE(child.has_value());
    REQUIRE(child->read_until(std::chrono::seconds{60}, [&] { return git.held(); }));
    writer.reset();
    reader.reset(); // it leaves now
    git.release();
    const auto exit = child->wait(std::chrono::seconds{30});
    INFO(child->err());
    CHECK(exit.value_or(Exit{}).code == 141);
    std::ifstream file(link / "state.json");
    const auto state =
        boost::json::parse(std::string{std::istreambuf_iterator<char>{file}, {}}).as_object();
    CHECK(state.at("state").as_string() == "stopped");
    CHECK(state.at("reason").as_string() == "done, but its report or its end could not be written");
}

TEST_CASE("e2e: one SIGTERM ends lol when nobody reads what it prints", "[e2e]") {
    struct Unread {
        std::string flags;
        Rig world;
        lol::os::Fd reader;
        Child child;
    };

    // Side by side: each waits 2 s for its reader once it was told to stop.
    std::vector<Unread> started;
    for (const auto* flags : {"", "--json", "--json 2>&1"}) {
        INFO(flags);
        ScriptedModel model{kModel};
        model.main(
            {{Say{std::string(200'000, 'x') + "\nChanged: nothing.\nVerified: nothing to run.\n"
                                              "Deferred: nothing.\nNext: nothing."}}});
        model.judge({ScriptedModel::met()});
        auto r = rig(std::move(model));
        // An ordinary pipe, as a shell's `|` makes it: macOS says that a named one has room when a
        // whole write has not (00-thesis.md § Limits).
        std::array<int, 2> pipe{-1, -1};
        REQUIRE(::pipe(pipe.data()) == 0);
        lol::os::Fd reader{pipe[0]};
        const lol::os::Fd writer{pipe[1]}; // the child's
        REQUIRE(::fcntl(reader.get(), F_SETFD, FD_CLOEXEC) == 0);
        auto child =
            Child::spawn({.argv = {"/bin/sh",
                                   "-c",
                                   std::format("exec \"$0\" -p hi </dev/null >\"$1\" {}", flags),
                                   lol_binary().string(),
                                   std::format("/dev/fd/{}", writer.get())},
                          .cwd = r.repo.root(),
                          .env = r.world.env(),
                          .stdin_data = {}});
        REQUIRE(child.has_value());
        started.push_back(Unread{.flags = flags,
                                 .world = std::move(r),
                                 .reader = std::move(reader),
                                 .child = std::move(*child)});
    }
    for (auto& unread : started) {
        INFO(unread.flags);
        REQUIRE(unread.child.read_until(std::chrono::seconds{60}, [&] { // lol waits for the reader
            return lol::test::full(unread.reader.get());
        }));
        unread.child.signal(SIGTERM);
    }
    for (auto& unread : started) {
        INFO(unread.flags);
        const auto exit = unread.child.wait(std::chrono::seconds{30});
        INFO(unread.child.err());
        CHECK(exit.value_or(Exit{}).code == 1); // Exit{} is -1: fails when missing
    }
}

TEST_CASE("e2e: a run whose end lol.db did not take is not exit 0", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"THE-END\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\n"
                     "Next: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    std::filesystem::create_directories(r.world.home() / ".lol");
    auto db = lol::store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    REQUIRE(db->exec("CREATE TRIGGER full BEFORE INSERT ON messages "
                     "WHEN NEW.content_json LIKE '%THE-END%' "
                     "BEGIN SELECT RAISE(ABORT, 'disk full'); END"));
    const auto ran = r.world.run(r.repo.root(), {"-p", "hi"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 1);
    CHECK(ran->out.contains("THE-END"));
    CHECK(ran->err.contains("the end of this run could not be saved ("));
    CHECK(ran->err.contains("disk full")); // the cause, and not where a log is
}

TEST_CASE("e2e: lol -p started with stdin closed runs, and does not wait on itself", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"Done.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    const auto result =
        run_capture({"/bin/sh", "-c", R"("$0" -p 'summarise this' <&-)", lol_binary().string()},
                    r.repo.root(),
                    r.world.env(),
                    std::chrono::seconds{30});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    CHECK_FALSE(result->err.contains("waiting for stdin"));
}

TEST_CASE("e2e: SIGTERM while lol -p --json waits for stdin still ends with `done`", "[e2e]") {
    ScriptedModel model{kModel};
    auto r = rig(std::move(model));
    const auto result = run_capture(
        {"/bin/sh",
         "-c",
         // stdin is a fifo the shell holds open: lol waits for its end, says so, then is stopped.
         R"(d=$(mktemp -d); trap 'cat "$d/err" >&2; rm -rf "$d"' EXIT; mkfifo "$d/in"; )"
         R"("$0" -p --json 'summarise this' <"$d/in" 2>"$d/err" & lol=$!; exec 3>"$d/in"; )"
         R"(i=0; until grep -q 'waiting for stdin' "$d/err" || [ $i -ge 600 ]; )"
         R"(do i=$((i+1)); sleep 0.1; done; kill -TERM $lol; wait $lol)",
         lol_binary().string()},
        r.repo.root(),
        r.world.env());
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 1);
    CHECK(result->err.contains("waiting for stdin"));
    CHECK(result->out.contains(R"("t":"done")"));
    CHECK(result->out.contains("stopped by signal"));
}

TEST_CASE("e2e: lol -p into a closed pipe exits 141 quietly, --json | head -1 too", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Call{"t1", "bash", R"({"command":"sleep 60"})"}},
                {Say{"ok\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    // The stream: the reader leaves after the first event, while a tool would run a minute.
    const auto t0 = std::chrono::steady_clock::now();
    const auto json =
        run_capture({"bash",
                     "-c",
                     "\"$0\" -p --json 'wait' </dev/null 2>err.txt | head -1 >/dev/null; "
                     "echo \"status=${PIPESTATUS[0]}\"; cat err.txt",
                     lol_binary().string()},
                    r.repo.root(),
                    r.world.env());
    REQUIRE(json.has_value());
    INFO(show(*json));
    CHECK(json->out.starts_with("status=141\n"));
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds{40});

    // The report, as the run goes on: its reader is gone before lol starts.
    const auto plain = run_capture({"bash",
                                    "-c",
                                    "exec 3>&1; exec 1> >(true); sleep 0.5; \"$0\" -c -p 'say ok' "
                                    "</dev/null 2>err.txt; echo \"status=$?\" >&3; cat err.txt >&3",
                                    lol_binary().string()},
                                   r.repo.root(),
                                   r.world.env());
    REQUIRE(plain.has_value());
    INFO(show(*plain));
    CHECK(plain->out.starts_with("status=141\n"));
    CHECK_FALSE(plain->out.contains("lol: "));
}

TEST_CASE("e2e: lol --version onto a full disk exits 1 and says so", "[e2e]") {
    const TempDir dir{"lol-e2e-full"}; // err.txt is this test's own
    const auto result =
        run_capture({"bash",
                     "-c",
                     std::format("\"$0\" --version 1{} 2>err.txt; echo \"status=$?\"; cat err.txt",
                                 lol::test::kFullDisk),
                     lol_binary().string()},
                    dir.path(),
                    {"PATH=/usr/bin:/bin"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->out.starts_with("status=1\n"));
    CHECK(result->out.contains("lol: "));
}

TEST_CASE("e2e: lol with stdout and stderr both full exits, never aborts", "[e2e]") {
    struct Case {
        std::string flag;
        int status;
    };

    const TempDir dir{"lol-e2e-both-full"};
    for (const auto& c :
         {Case{.flag = "-h", .status = 1}, Case{.flag = "--no-such", .status = 2}}) {
        INFO(c.flag);
        const auto result = run_capture(
            {"bash",
             "-c",
             std::format("\"$0\" \"$1\" 1{0} 2{0}; echo \"status=$?\"", lol::test::kFullDisk),
             lol_binary().string(),
             c.flag},
            dir.path(),
            {"PATH=/usr/bin:/bin"});
        REQUIRE(result.has_value());
        INFO(show(*result));
        CHECK(result->out.starts_with(std::format("status={}\n", c.status)));
    }
}

TEST_CASE("e2e: lol -p on a terminal prints the report without its escape sequences", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"\x1b]0;pwned-title\x07"
                     "REPORT-TEXT\x1b[2J\x1b]52;c;cHduZWQ=\x07\nChanged: nothing.\n"
                     "Verified: nothing to run.\nDeferred: nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    auto r = rig(std::move(model));
    auto child = r.world.start(r.repo.root(), {"-p", "say it"}, true);
    REQUIRE(child.has_value());
    const auto exit = child->wait(std::chrono::seconds{60});
    REQUIRE(exit.has_value());
    INFO(child->out());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing
    CHECK(child->out().contains("REPORT-TEXT"));
    CHECK_FALSE(child->out().contains("\x1b]0;"));
    CHECK_FALSE(child->out().contains("\x1b]52;"));
    CHECK_FALSE(child->out().contains("\x1b[2J"));
}

TEST_CASE("e2e: the `!command` keys of several providers are run side by side at start", "[e2e]") {
    ScriptedModel model{kModel};
    model.main({{Say{"ok\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\n"
                     "Next: nothing."}}});
    model.judge({ScriptedModel::met()});
    const auto r = rig(std::move(model));
    const auto met = r.world.home() / "met";
    std::filesystem::create_directories(met);
    std::filesystem::create_directories(r.world.home() / ".lol");
    std::ofstream config(r.world.home() / ".lol" / "config.toml");
    // Each command waits until all three run: one after another, the first gives up alone.
    // Three commands, not one: the same command runs once for all who ask.
    for (const auto* name : {"slow-a", "slow-b", "slow-c"}) {
        config << std::format("[{0}]\nurl = \"{1}\"\n"
                              "key = \"!cd ~/met && touch {0} && for i in $(seq 400); do "
                              "[ -e slow-a ] && [ -e slow-b ] && [ -e slow-c ] && echo {0} && "
                              "exit; sleep 0.05; done; touch alone\"\n\n",
                              name,
                              r.provider->base_url());
    }
    config.close();
    const auto ran = r.world.run(r.repo.root(), {"-p", "say ok"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    for (const auto* name : {"slow-a", "slow-b", "slow-c"}) {
        INFO(name);
        CHECK(std::filesystem::exists(met / name));
    }
    CHECK_FALSE(std::filesystem::exists(met / "alone"));
}
