// Leaves nothing behind (09-app.md step 4): a run with a background dev server, a long bash,
// two subagents and an MCP stdio server ends — by Esc + /exit, or by kill -9 of lol — and
// within 3 s (`time_to_end`) no process of the run is alive, nothing is a zombie, and no lock or
// heavy slot is held. After a crash, the next lol start must also leave nothing stale.
#include "lol/config/project.hpp"
#include "lol/config/scratchpad.hpp"

#include "../support/mount_ids.hpp" // shared with the unit tests
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/procs.hpp"
#include "support/scripted_model.hpp"
#include <fcntl.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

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
         Call{"t3", "mcp", R"({"action":"call","server":"fake","tool":"ping"})"}},
        {Call{"t4", "bash", R"({"command":"./long.sh"})"}},
    });
    model.agent("AGENT-A", {{Call{"a0", "bash", R"({"command":"./long.sh"})"}}});
    model.agent("AGENT-B", {{Call{"b0", "bash", R"({"command":"./long.sh"})"}}});
    model.judge({ScriptedModel::not_met("keep going")});
    return model;
}

// Every process of the run but lol itself, zombies included. lol starts each tool in a session of
// its own (no controlling terminal), so the run is not lol's session: it is what descends from
// this test, the subreaper of whatever lol leaves orphaned.
std::vector<ProcInfo> run_members(pid_t lol) {
    auto procs = descendants_of(::getpid());
    std::erase_if(procs, [lol](const ProcInfo& p) { return p.pid == lol; });
    return procs;
}

// The run's processes that are alive (not zombies).
std::vector<ProcInfo> alive_in(pid_t lol) {
    auto procs = run_members(lol);
    std::erase_if(procs, [](const ProcInfo& p) { return p.state == 'Z'; });
    return procs;
}

std::size_t count_comm(const std::vector<ProcInfo>& procs, std::string_view comm) {
    return static_cast<std::size_t>(
        std::ranges::count_if(procs, [&](const ProcInfo& p) { return p.comm.starts_with(comm); }));
}

// The busy fixtures write a file into $E2E_READY_DIR as soon as their child is up. Files appear
// once and stay: unlike a /proc comm scan they cannot be late, reordered or misread under load.
// Four markers make the run busy: the dev server, two agents' ./long.sh and main's ./long.sh.
std::vector<std::string> ready_markers(const std::filesystem::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        return names;
    }
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!ec) {
            names.push_back(entry.path().filename().string());
        }
    }
    std::ranges::sort(names);
    return names;
}

bool busy_from_markers(const std::vector<std::string>& names) {
    const auto count = [&](std::string_view prefix) {
        return std::ranges::count_if(names,
                                     [&](const std::string& n) { return n.starts_with(prefix); });
    };
    return count("long.") >= 3 && count("devserver.") >= 1;
}

std::string describe_markers(const std::filesystem::path& dir) {
    std::string out;
    for (const auto& name : ready_markers(dir)) {
        out += name;
        out += ' ';
    }
    return out;
}

// The deadline bounds the wait only for diagnostics; readiness itself is the monotonic marker
// event, never a snapshot of the process table.
bool wait_until_busy(Child& lol,
                     const std::filesystem::path& ready_dir,
                     std::chrono::seconds timeout) {
    return lol.read_until(timeout, [&] { return busy_from_markers(ready_markers(ready_dir)); });
}

// How long the run has to be gone. Its commands sleep for a day, so none ends by itself: what this
// holds is that lol waits for nothing. 3 s; on a machine so busy that the run took more than half
// of that to get going, twice what it took.
std::chrono::milliseconds time_to_end(std::chrono::steady_clock::duration time_to_busy) {
    return std::max<std::chrono::milliseconds>(
        3s, std::chrono::duration_cast<std::chrono::milliseconds>(2 * time_to_busy));
}

// Polls until `done` holds for the run's live processes; false at the timeout.
template <class Pred>
bool wait_for_procs(Child& lol, std::chrono::milliseconds timeout, Pred done) {
    return lol.read_until(timeout, [&] { return done(alive_in(lol.pid())); });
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

// The server is a child of what lol starts, as npx starts node: a signal to the first alone, or its
// death with lol, leaves the second.
void write_mcp_json(const FixtureRepo& repo) {
    std::ofstream out(repo.root() / ".mcp.json");
    out << std::format(
        R"({{"mcpServers":{{"fake":{{"command":"sh","args":["-c","\"$0\" --linger; :","{}"]}}}}}})",
        LOL_E2E_FAKE_MCP);
}

// This world's scratchpads, in the real /tmp (never $TMPDIR), named by its home's hash: another
// lol's on this box are not ours.
std::vector<std::filesystem::path> pads_of(const LolWorld& world) {
    const auto home = lol::config::path_hash(world.home() / ".lol") + "-";
    std::vector<std::filesystem::path> pads;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(lol::config::scratchpads_root(), ec), end;
         !ec && it != end;
         it.increment(ec)) {
        if (it->path().filename().string().starts_with(home)) {
            pads.push_back(it->path());
        }
    }
    return pads;
}

// The live lol's scratchpad, with a marker written in it: what its exit must take.
std::filesystem::path marked_pad(const LolWorld& world) {
    const auto pads = pads_of(world);
    REQUIRE(pads.size() == 1);
    std::ofstream(pads.front() / "marker.txt") << "made by the run";
    REQUIRE(std::filesystem::exists(pads.front() / "marker.txt"));
    return pads.front();
}

// Without a mount id from statx (Linux < 5.8) lol cannot prove a pad is on its root's mount and
// keeps it whole by design (07-storage § The scratchpad): then it must still be there.

void check_nothing_left(const Child& lol,
                        const LolWorld& world,
                        const FixtureRepo& repo,
                        const std::filesystem::path& pad) {
    const auto left = alive_in(lol.pid());
    INFO("still alive:\n" << describe(left));
    CHECK(left.empty());
    const auto zombies = run_members(lol.pid());
    INFO("zombies:\n" << describe(zombies));
    CHECK(zombies.empty());
    CHECK(lock_files(repo.root() / "tmp" / "lol").empty());
    CHECK(lock_files(world.home() / ".lol" / "locks").empty());
    // The run's own pad went, marker and all, by lol or by its guard after a kill -9; and so did
    // every other of this home's (the next start's).
    if (!lol::test::kernel_gives_mount_ids()) {
        CHECK(std::filesystem::exists(pad / "marker.txt"));
        for (const auto& kept : pads_of(world)) {
            std::error_code ignored;
            std::filesystem::remove_all(kept, ignored); // ours to clean up, then
        }
        return;
    }
    CHECK_FALSE(std::filesystem::exists(pad));
    CHECK(pads_of(world).empty());
}

} // namespace

TEST_CASE("e2e: readiness is a fixture signal, not a process-table race", "[e2e]") {
    // An out-of-order /proc snapshot: all four fixtures have started, but the scan sees only one
    // sleep. The old count_comm(procs, "sleep") >= 4 predicate answered "not ready" here and the
    // run timed out after 60 s; the markers have already happened and cannot be un-happened.
    const std::vector<ProcInfo> late{{.pid = 100, .comm = "sleep"},
                                     {.pid = 101, .comm = "lol_e2e_fake_mc"}};
    CHECK(count_comm(late, "sleep") < 4);
    CHECK(busy_from_markers({"long.100", "long.101", "long.102", "devserver.99"}));
}

TEST_CASE("e2e: Esc then /exit leaves no process, zombie or lock behind", "[e2e][slow]") {
    SubreaperScope reaper;
    auto model = busy_script();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("busy", {.with_origin = false});
    REQUIRE(repo.has_value());
    write_mcp_json(*repo);
    LolWorld world{(*provider)->base_url()};
    const auto ready_dir = world.home() / "ready";
    std::filesystem::create_directories(ready_dir);
    world.set(std::format("E2E_READY_DIR={}", ready_dir.string()));

    const auto started = std::chrono::steady_clock::now();
    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2)); // the editor's own prompt: it owns the tty now
    REQUIRE(lol->write("start everything\r"));
    const bool busy = wait_until_busy(*lol, ready_dir, 60s);
    const auto limit = time_to_end(std::chrono::steady_clock::now() - started);
    INFO("ready markers: " << describe_markers(ready_dir));
    INFO("output so far:\n" << lol->out());
    INFO(model.misses_text());
    INFO("requests: " << (*provider)->requests().size());
    INFO("session:\n" << describe(run_members(lol->pid())));
    REQUIRE(busy);
    const auto pad = marked_pad(world);
    // The MCP call is an earlier turn than main's ./long.sh, so the server is up once the
    // markers are. Keep the process assertion, without making readiness a comm-count race.
    CHECK(count_comm(alive_in(lol->pid()), "lol_e2e_fake_mc") >= 1);

    // Three foreground ./long.sh (main and the two agents) and the background dev server.
    REQUIRE(count_comm(alive_in(lol->pid()), "long.sh") == 3);
    REQUIRE(lol->write("\x1b"));
    // Esc interrupts main's step: its foreground command stops, while the background dev
    // server (a task that outlives the step) keeps running until /exit.
    const bool interrupted = wait_for_procs(*lol, 10s, [](const std::vector<ProcInfo>& procs) {
        return count_comm(procs, "long.sh") < 3;
    });
    const auto after_esc = alive_in(lol->pid());
    INFO("after Esc:\n" << describe(after_esc));
    CHECK(interrupted);
    CHECK(count_comm(after_esc, "devserver.sh") == 1);
    // One deadline for both: lol exits and everything it started is gone.
    const auto deadline = std::chrono::steady_clock::now() + limit;
    const auto before_exit = lol->out().size();
    REQUIRE(lol->write("/exit\r"));
    // This test is the subreaper: orphaned grandchildren come here, and it reaps them, as init
    // would, for no zombie is to be left either.
    std::optional<Exit> exit;
    while (!exit && std::chrono::steady_clock::now() < deadline) {
        exit = lol->wait(100ms);
        reaper.reap_orphans(lol->pid());
    }
    INFO("lol.log:\n" << read_log(world));
    // A sanitizer's report comes last, on the terminal: without it a red run names no cause.
    INFO("output since /exit:\n" << lol->out().substr(before_exit));
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0); // Exit{} is -1: fails when missing

    while (std::chrono::steady_clock::now() < deadline) { // what is gone does not come back
        reaper.reap_orphans(lol->pid());
        if (run_members(lol->pid()).empty()) {
            break;
        }
        std::this_thread::sleep_for(20ms);
    }
    check_nothing_left(*lol, world, *repo, pad);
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
    const auto ready_dir = world.home() / "ready";
    std::filesystem::create_directories(ready_dir);
    world.set(std::format("E2E_READY_DIR={}", ready_dir.string()));

    const auto started = std::chrono::steady_clock::now();
    auto lol = world.start(repo->root(), {"-p", "start everything"}, /*pty=*/false);
    REQUIRE(lol.has_value());
    const bool busy = wait_until_busy(*lol, ready_dir, 60s);
    const auto limit = time_to_end(std::chrono::steady_clock::now() - started);
    INFO("ready markers: " << describe_markers(ready_dir));
    INFO("stderr so far:\n" << lol->err());
    INFO(model.misses_text());
    INFO("requests: " << (*provider)->requests().size());
    INFO("session:\n" << describe(run_members(lol->pid())));
    REQUIRE(busy);
    CHECK(count_comm(alive_in(lol->pid()), "lol_e2e_fake_mc") >= 1);

    const auto pad = marked_pad(world);
    lol->signal(SIGKILL);
    // Counted from the kill, not from when wait() finished draining lol's pipes.
    const auto deadline = std::chrono::steady_clock::now() + limit;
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
        left = run_members(lol->pid()); // a zombie is a leftover too
        gone_in_time = left.empty() && std::chrono::steady_clock::now() <= deadline;
    }
    INFO("left after kill -9:\n" << describe(left));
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
    // The second lol's guard outlives it by a moment and is orphaned to this test, the
    // subreaper: give it the same time, reaping as init would, before counting what is left.
    (void)wait_for_procs(*lol, limit, [&](const std::vector<ProcInfo>& alive) {
        reaper.reap_orphans(lol->pid());
        return alive.empty();
    });
    reaper.reap_orphans(lol->pid());
    check_nothing_left(*lol, again, *repo, pad);
}
