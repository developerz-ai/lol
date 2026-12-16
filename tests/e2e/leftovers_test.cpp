// Leaves nothing behind (09-app.md step 4): a run with a background dev server, a long bash,
// two subagents and an MCP stdio server ends — by Esc + /exit, or by kill -9 of lol — and
// within 3 s no process of the run is alive, nothing is a zombie, and no lock or heavy slot is
// held. After a crash, the next lol start must also leave nothing stale.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/procs.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <csignal>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <thread>

#ifndef LOL_E2E_FAKE_MCP
#error "LOL_E2E_FAKE_MCP must name the fake MCP server binary (set by CMake)"
#endif

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

ScriptedModel busy_script() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({
        {Call{"t0", "bash", R"({"command":"./devserver.sh","background":true})"},
         Call{"t1",
              "task",
              R"({"role":"worker","prompt":"AGENT-A run ./long.sh","background":true})"},
         Call{"t2",
              "task",
              R"({"role":"worker","prompt":"AGENT-B run ./long.sh","background":true})"},
         Call{"t3", "mcp_call", R"({"server":"fake","tool":"ping"})"}},
        {Call{"t4", "bash", R"({"command":"./long.sh"})"}},
    });
    model.agent("AGENT-A", {{Call{"a0", "bash", R"({"command":"./long.sh"})"}}});
    model.agent("AGENT-B", {{Call{"b0", "bash", R"({"command":"./long.sh"})"}}});
    model.judge({ScriptedModel::not_met("keep going")});
    return model;
}

// Alive (not zombie) processes of the run's session, except lol itself.
std::vector<ProcInfo> alive_in(pid_t sid, pid_t lol) {
    auto procs = session_members(sid, lol);
    std::erase_if(procs, [](const ProcInfo& p) { return p.state == 'Z'; });
    return procs;
}

std::size_t count_comm(const std::vector<ProcInfo>& procs, std::string_view comm) {
    return static_cast<std::size_t>(
        std::ranges::count_if(procs, [&](const ProcInfo& p) { return p.comm.starts_with(comm); }));
}

// Waits until the whole busy run is up: 4 long sleeps (dev server, 2 agents, main) and the MCP
// server.
bool wait_until_busy(pid_t sid, pid_t lol, std::chrono::seconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto procs = alive_in(sid, lol);
        // The kernel cuts comm to 15 chars: lol_e2e_fake_mcp shows as lol_e2e_fake_mc.
        if (count_comm(procs, "sleep") >= 4 && count_comm(procs, "lol_e2e_fake_mc") >= 1) {
            return true;
        }
        std::this_thread::sleep_for(100ms);
    }
    return false;
}

// Polls until `done` holds for the run's live processes; false at the timeout.
template <class Pred>
bool wait_for_procs(pid_t sid, pid_t lol, std::chrono::seconds timeout, Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (done(alive_in(sid, lol))) {
            return true;
        }
        std::this_thread::sleep_for(100ms);
    }
    return false;
}

std::vector<std::filesystem::path> lock_files(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) {
        return out;
    }
    for (const auto& e : std::filesystem::recursive_directory_iterator(dir, ec)) {
        if (e.path().extension() == ".lock") {
            out.push_back(e.path());
        }
    }
    return out;
}

std::string read_log(const LolWorld& world) {
    std::ifstream in(world.home() / ".lol" / "logs" / "lol.log");
    return {std::istreambuf_iterator<char>(in), {}};
}

void write_mcp_json(const FixtureRepo& repo) {
    std::ofstream out(repo.root() / ".mcp.json");
    out << std::format(R"({{"mcpServers":{{"fake":{{"command":"{}","args":["--linger"]}}}}}})",
                       LOL_E2E_FAKE_MCP);
}

void check_nothing_left(const Child& lol, const LolWorld& world, const FixtureRepo& repo) {
    const auto left = alive_in(lol.pid(), lol.pid());
    INFO("alive after 3 s:\n" << describe(left));
    CHECK(left.empty());
    const auto zombies = session_members(lol.pid(), lol.pid());
    INFO("zombies:\n" << describe(zombies));
    CHECK(zombies.empty());
    CHECK(lock_files(repo.root() / "tmp" / "lol").empty());
    CHECK(lock_files(world.home() / ".lol" / "locks").empty());
}

} // namespace

TEST_CASE("e2e: Esc then /exit leaves no process, zombie or lock behind", "[e2e][slow]") {
    SubreaperScope reaper;
    auto model = busy_script();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("busy", {.with_origin = false});
    REQUIRE(repo.has_value());
    write_mcp_json(*repo);
    LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2)); // the editor's own prompt: it owns the tty now
    REQUIRE(lol->write("start everything\r"));
    const bool busy = wait_until_busy(lol->pid(), lol->pid(), 60s);
    INFO("output so far:\n" << lol->out());
    INFO(model.misses_text());
    INFO("requests: " << (*provider)->requests().size());
    INFO("session:\n" << describe(session_members(lol->pid(), lol->pid())));
    REQUIRE(busy);

    // Three foreground ./long.sh (main and the two agents) and the background dev server.
    REQUIRE(count_comm(alive_in(lol->pid(), lol->pid()), "long.sh") == 3);
    REQUIRE(lol->write("\x1b"));
    // Esc interrupts main's step: its foreground command stops, while the background dev
    // server (a task that outlives the step) keeps running until /exit.
    const bool interrupted =
        wait_for_procs(lol->pid(), lol->pid(), 10s, [](const std::vector<ProcInfo>& procs) {
            return count_comm(procs, "long.sh") < 3;
        });
    const auto after_esc = alive_in(lol->pid(), lol->pid());
    INFO("after Esc:\n" << describe(after_esc));
    CHECK(interrupted);
    CHECK(count_comm(after_esc, "devserver.sh") == 1);
    // One deadline for both: lol exits and everything it started is gone within 3 s of /exit.
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    REQUIRE(lol->write("/exit\r"));
    // This test is the subreaper: orphaned grandchildren come here, and until they are reaped
    // their zombies still count as group members, so reap while lol shuts down (as init would).
    std::optional<Exit> exit;
    while (!exit && std::chrono::steady_clock::now() < deadline) {
        exit = lol->wait(100ms);
        reaper.reap_orphans(lol->pid());
    }
    INFO("lol.log:\n" << read_log(world));
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing

    std::this_thread::sleep_until(deadline);
    reaper.reap_orphans(lol->pid());
    check_nothing_left(*lol, world, *repo);
}

TEST_CASE("e2e: kill -9 of lol leaves no process behind, and the next start is clean",
          "[e2e][slow]") {
    SubreaperScope reaper;
    auto model = busy_script();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("busy", {.with_origin = false});
    REQUIRE(repo.has_value());
    write_mcp_json(*repo);
    LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {"-p", "start everything"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    const bool busy = wait_until_busy(lol->pid(), lol->pid(), 60s);
    INFO("stderr so far:\n" << lol->err());
    INFO(model.misses_text());
    INFO("requests: " << (*provider)->requests().size());
    INFO("session:\n" << describe(session_members(lol->pid(), lol->pid())));
    REQUIRE(busy);

    lol->signal(SIGKILL);
    // "Within 3 s" counts from the kill, not from when wait() finished draining lol's pipes.
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    std::optional<Exit> exit;
    std::vector<ProcInfo> left;
    bool gone_in_time = false;
    while (!gone_in_time && std::chrono::steady_clock::now() < deadline) {
        if (!exit) {
            exit = lol->wait(50ms);
        } else {
            std::this_thread::sleep_for(50ms);
        }
        reaper.reap_orphans(lol->pid());
        left = session_members(lol->pid(), lol->pid()); // a zombie is a leftover too
        gone_in_time = left.empty() && std::chrono::steady_clock::now() <= deadline;
    }
    INFO("left 3 s after kill -9:\n" << describe(left));
    CHECK(gone_in_time);
    if (!exit) {
        exit = lol->wait(5s); // only its pipes were still open
    }
    REQUIRE(exit.has_value());
    CHECK((exit.has_value() && exit->signal == SIGKILL));

    // The next start sweeps what the crash recorded (pgids, session lock, heavy slots).
    ScriptedModel quick{"claude-e2e-1"};
    quick.main({{Say{"Nothing to do.\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    quick.judge({ScriptedModel::met()});
    auto provider2 = FakeProvider::start(quick.responder());
    REQUIRE(provider2.has_value());
    std::filesystem::remove(repo->root() / ".mcp.json");
    LolWorld again = std::move(world);
    // Same HOME (same lol.db and locks), new provider address.
    again.set(std::format("ANTHROPIC_BASE_URL={}", (*provider2)->base_url()));
    const auto next = again.run(repo->root(), {"-p", "status"});
    REQUIRE(next.has_value());
    INFO(show(*next));
    INFO(quick.misses_text());
    CHECK(next->exit.code == 0);
    check_nothing_left(*lol, again, *repo);
}
