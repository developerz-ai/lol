#include "lol/agent/brief.hpp"
#include "lol/agent/subagents.hpp"
#include "lol/app/plan_status.hpp"
#include "lol/tools/executor.hpp"

#include "support/agent_fakes.hpp"
#include "support/agent_surface.hpp"

#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// What the workers of a run learned reaches the next one with its first message (docs/idea/05).
namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using namespace std::chrono_literals;

constexpr std::string_view kHeading = "What this run learned already";

struct Rig : SurfaceRig {
    std::function<Learned()> learned;
    std::function<std::string(std::string_view)> scrub;
    std::size_t width = 4;
    asio::any_io_executor blocking{}; // none: read inline

    Rig() {
        shell.on("git status --porcelain", 0, "");
        provider.respond([](const auto&) { return FakeProvider::Reply(say("Status: done")); });
    }

    std::shared_ptr<Hive> make(const asio::any_io_executor& ex) {
        HiveSetup setup;
        setup.width = width;
        setup.brief_template = "ROLE={{role}}\nFILES={{files_owned}}";
        setup.plan_brief = "PLAN WELL";
        setup.advisor_brief = "ADVISE";
        setup.learned = learned;
        setup.scrub = scrub;
        return Hive::create(ex,
                            HiveDeps{.model = provider,
                                     .tools = tools,
                                     .observer = observer,
                                     .shell = shell,
                                     .post = post,
                                     .ownership = ownership,
                                     .staff = staff,
                                     .resolver = resolver,
                                     .roles = roles,
                                     .cwd = dir.path(),
                                     .scratch_dir = dir.path() / "tmp/lol",
                                     .blocking = blocking},
                            setup);
    }

    // The message each agent began with, in the order they asked their model.
    [[nodiscard]] std::vector<std::string> first_messages() const {
        std::vector<std::string> out;
        for (const auto& request : provider.requests()) {
            out.push_back(text_of(request.messages.front()));
        }
        return out;
    }
};

boost::json::object worker(std::string_view prompt) {
    return {{"prompt", prompt}, {"files_owned", boost::json::array{"src/**"}}};
}

asio::awaitable<CallOutcome> task(const std::shared_ptr<Hive>& hive, boost::json::object args) {
    auto tool = hive->task_tool();
    co_return co_await tool.run(call("t1", "task", std::move(args)), CallContext{"main", {}});
}

// Each of `tasks` to its end, one after another.
void run(Rig& rig, const std::vector<boost::json::object>& tasks) {
    run_async([&](auto ex) {
        return [](auto ex2,
                  Rig& r,
                  const std::vector<boost::json::object>& all) -> asio::awaitable<void> {
            const auto hive = r.make(ex2);
            for (const auto& args : all) {
                (void)co_await task(hive, args);
            }
            co_await hive->shutdown();
        }(ex, rig, tasks);
    });
}

Learned some_learned() {
    return {.from = "docs/plans/101-x/status.yml",
            .works = {"one build for all"},
            .tried_failed = {"a retry by hand", "a lock per file:\nit starved the writers"}};
}

constexpr std::string_view kSome =
    "# What this run learned already (from docs/plans/101-x/status.yml)\n"
    "Tried and failed:\n"
    "- a lock per file:\n"
    "  it starved the writers\n"
    "- a retry by hand\n"
    "Works:\n"
    "- one build for all";

} // namespace

TEST_CASE("hive: a new worker's first message ends with what the run learned, newest first",
          "[agent][hive]") {
    Rig rig;
    rig.learned = some_learned;
    run(rig, {worker("fix the lexer")});
    CHECK(rig.first_messages() ==
          std::vector<std::string>{std::format("fix the lexer\n\n{}", kSome)});
    // Not in what the workers of a role share, which the vendor has cached.
    const auto request = rig.provider.requests().at(0);
    CHECK_FALSE((request.system + request.system_tail).contains(kHeading));
}

TEST_CASE("hive: with nothing learned a worker's first message is main's brief to the byte",
          "[agent][hive]") {
    Rig rig;
    SECTION("no plan") {
    }
    SECTION("a plan whose lists are empty") {
        rig.learned = [] { return Learned{.from = "docs/plans/101-x/status.yml"}; };
    }
    SECTION("entries that say nothing") {
        rig.learned = [] { return Learned{.from = "x", .works = {"", " \n"}}; };
    }
    SECTION("a status.yml that is no YAML") {
        const auto plan = rig.dir.path() / "docs/plans/101-x";
        std::filesystem::create_directories(plan);
        std::ofstream(plan / "status.yml") << "works: [ \"never closed\ntried_failed: words\n";
        rig.learned = [root = rig.dir.path()] {
            return lol::app::learned_so_far(root, root, "docs/plans/101-x", {});
        };
    }
    SECTION("a reader that throws") {
        rig.learned = []() -> Learned { throw std::runtime_error("the disk is gone"); };
    }
    run(rig, {worker("fix the lexer")});
    CHECK(rig.first_messages() == std::vector<std::string>{"fix the lexer"});
}

TEST_CASE("hive: a fault while the learned lists are read is said, not swallowed",
          "[agent][hive]") {
    Rig rig;
    rig.learned = []() -> Learned { throw std::runtime_error("the disk is gone"); };
    run(rig, {worker("fix the lexer")});
    CHECK(rig.observer.notices ==
          std::vector<std::string>{
              "worker:src starts without what the run learned already: the disk is gone"});
}

TEST_CASE("hive: who reads, plans or advises is not told what others hold for true",
          "[agent][hive]") {
    Rig rig;
    std::atomic<int> asked{0};
    rig.learned = [&asked] {
        ++asked;
        return some_learned();
    };
    const auto role = [](std::string name) {
        return imports::RoleDef{.name = std::move(name),
                                .description = "a role of the repo",
                                .model = {},
                                .tools = {},
                                .body = "THE ROLE",
                                .path = {}};
    };
    rig.roles.roles = {role("cpp-reviewer"), role("porter")};
    run(rig,
        {{{"role", "review"}, {"prompt", "look"}},
         {{"role", "explore"}, {"prompt", "look"}},
         {{"role", "plan"}, {"prompt", "look"}},
         {{"role", "advisor"}, {"prompt", "look"}},
         // A repo's reviewer goes by any name; with no file to write it builds nothing.
         {{"role", "cpp-reviewer"}, {"prompt", "look"}}});
    const auto first = rig.first_messages();
    REQUIRE(first.size() == 5);
    CHECK(std::ranges::none_of(first, [](const auto& text) { return text.contains(kHeading); }));
    // A repo's own planner writes its plans, and is still one.
    rig.roles.roles.push_back(role("plan"));
    auto planner = worker("look");
    planner["role"] = "plan";
    planner["files_owned"] = boost::json::array{"docs/plans/**"};
    run(rig, {planner});
    CHECK(rig.first_messages().back() == "THE ROLE\n\nlook");
    CHECK(asked.load() == 0);

    auto porter = worker("port it");
    porter["role"] = "porter";
    run(rig, {porter});
    CHECK(rig.first_messages().back() == std::format("THE ROLE\n\nport it\n\n{}", kSome));
}

TEST_CASE("hive: a worker is told once: a follow-up is main's words alone", "[agent][hive]") {
    Rig rig;
    rig.learned = some_learned;
    run(rig, {worker("fix the lexer"), {{"id", "worker:src"}, {"prompt", "now the parser"}}});
    const auto requests = rig.provider.requests();
    REQUIRE(requests.size() == 2);
    CHECK(last_text(requests[1]) == "now the parser");
}

TEST_CASE("hive: a key in what the run learned is masked", "[agent][hive]") {
    Rig rig;
    rig.learned = [] { return Learned{.from = "x", .works = {"curl with KEY"}}; };
    rig.scrub = [](std::string_view text) {
        std::string out(text);
        if (const auto at = out.find("KEY"); at != std::string::npos) {
            out.replace(at, 3, "<redacted>");
        }
        return out;
    };
    run(rig, {worker("fix the lexer")});
    CHECK(rig.first_messages().at(0).ends_with("Works:\n- curl with <redacted>"));
}

TEST_CASE("hive: a worker cuts no key in two, either", "[agent][hive]") {
    // Failure first: main's agent alone had what takes keys out.
    Rig rig;
    rig.scrub = without_fake_key;
    rig.tools.add("read", [](const auto& c, const auto&) {
        return ok(c, keys_from(3, 2 * lol::tools::kStepCapBytes));
    });
    rig.provider.push(calls({call("r", "read", {{"path", "a"}})}));
    run(rig, {worker("fix the lexer")});
    const auto requests = rig.provider.requests();
    REQUIRE(requests.size() == 2);
    const auto& last = requests[1].messages.back();
    const auto* const result = std::get_if<lol::provider::ToolResult>(&last.parts.front());
    REQUIRE(result != nullptr);
    CHECK(result->content.contains("[… output saved: "));
    CHECK_FALSE(holds_part_of_key(result->content));
}

TEST_CASE("hive: what the run learned is read as the worker starts, off its thread",
          "[agent][hive][concurrency]") {
    asio::thread_pool pool(1);
    Rig rig;
    rig.blocking = pool.get_executor();
    rig.width = 1; // the second waits in line while the first learns something
    const auto disk =
        asio::post(pool, asio::use_future([] { return std::this_thread::get_id(); })).get();
    std::atomic<int> elsewhere{0};
    std::mutex mu;
    Learned now{.from = "docs/plans/101-x/status.yml"};
    rig.learned = [&] {
        elsewhere += std::this_thread::get_id() == disk ? 0 : 1;
        const std::scoped_lock lock(mu);
        return now;
    };
    rig.provider.respond([&](const auto&) {
        const std::scoped_lock lock(mu);
        now.tried_failed.emplace_back("a retry by hand");
        return FakeProvider::Reply(say("Status: done"));
    });
    run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<void> {
            const auto hive = r.make(ex2);
            for (const auto* glob : {"a/**", "b/**"}) {
                (void)co_await task(hive,
                                    {{"prompt", glob},
                                     {"files_owned", boost::json::array{glob}},
                                     {"background", true}});
            }
            asio::steady_timer pause(ex2);
            for (int i = 0; i < 5000 && r.provider.requests().size() < 2; ++i) {
                pause.expires_after(2ms);
                co_await pause.async_wait(asio::use_awaitable);
            }
            co_await hive->shutdown();
        }(ex, rig);
    });
    const auto first = rig.first_messages();
    REQUIRE(first.size() == 2);
    CHECK(first[0] == "a/**");
    CHECK(first[1].contains("Tried and failed:\n- a retry by hand"));
    CHECK(elsewhere.load() == 0);
}

TEST_CASE("learned block: cut at 2 KB on an entry, the newest of both lists kept", "[agent]") {
    Learned learned{.from = "docs/plans/101-x/status.yml"};
    for (int i = 0; i < 200; ++i) {
        learned.works.push_back(std::format("way {} kept the suite green.", i));
        learned.tried_failed.push_back(std::format("way {} ended in the same red test.", i));
    }
    const auto block = learned_block(learned, {});
    CHECK(block.size() <= kLearnedBytes);
    CHECK(block.size() > kLearnedBytes - 100); // full, but for an entry
    CHECK(block.contains("Tried and failed:\n- way 199 ended in the same red test.\n- way 198 "));
    CHECK(block.contains("Works:\n- way 199 kept the suite green.\n- way 198 "));
    std::size_t entries = 0;
    for (std::string_view rest = block; !rest.empty();) {
        const auto line = rest.substr(0, rest.find('\n'));
        rest.remove_prefix(std::min(rest.size(), line.size() + 1));
        if (line.starts_with("- ")) {
            ++entries;
            CHECK(line.ends_with('.')); // whole
        }
    }
    CHECK(block.ends_with(std::format("\n({} more in that file)", 400 - entries)));
}

TEST_CASE("learned block: an entry that does not fit ends its list, and no older one stands in",
          "[agent]") {
    const Learned learned{.from = "x",
                          .works = {"one build for all"},
                          .tried_failed = {"older", std::string(kLearnedBytes, 'x')}};
    CHECK(learned_block(learned, {}) == "# What this run learned already (from x)\n"
                                        "Works:\n"
                                        "- one build for all\n"
                                        "(2 more in that file)");
}

TEST_CASE("learned block: a snippet keeps its lines and how deep each stands", "[agent]") {
    const Learned learned{.from = "x", .works = {"\n  deeper\nmake\n\tall\n"}};
    CHECK(learned_block(learned, {}) == "# What this run learned already (from x)\n"
                                        "Works:\n"
                                        "-   deeper\n"
                                        "  make\n"
                                        "  \tall");
}

TEST_CASE("learned block: the file is named so that this agent opens the one it came from",
          "[agent]") {
    const Learned learned{.from = "/repo/docs/plans/101-x/status.yml", .works = {"it"}};
    const auto named = [&learned](const std::filesystem::path& cwd) {
        const auto block = learned_block(learned, cwd);
        return block.substr(0, block.find('\n'));
    };
    CHECK(named("/repo") == "# What this run learned already (from docs/plans/101-x/status.yml)");
    // A worktree has its branch's own copy at that path, and a package below the root has none.
    for (const auto* cwd : {"/repo/.claude/worktrees/top", "/repo/packages/api"}) {
        CHECK(named(cwd) ==
              "# What this run learned already (from /repo/docs/plans/101-x/status.yml)");
    }
}
