#include "lol/app/command.hpp"
#include "lol/app/startup.hpp"
#include "lol/config/scrub.hpp"
#include "lol/net/https_client.hpp"
#include "lol/proc/spawn.hpp"
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/maintenance.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/store/sessions.hpp"
#include "lol/tools/process.hpp"

#include "support/fake_key.hpp"
#include "support/net_fakes.hpp"
#include "support/process_state.hpp"
#include "support/store_fakes.hpp"
#include "support/tools_fakes.hpp"
#include <sys/resource.h>
#if defined(__APPLE__)
#include <pthread/qos.h>
#else
#include <sched.h>
#endif
#include <unistd.h>

#include <SQLiteCpp/Database.h>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using lol::app::BackgroundTasks;
using namespace std::chrono_literals;

TEST_CASE("app: the checked-out branch is read without a git process", "[app]") {
    using lol::app::head_branch;
    const lol::test::TempDir d;
    const auto put = [&](const std::string& rel, std::string_view text) {
        std::filesystem::create_directories((d.path() / rel).parent_path());
        std::ofstream(d.path() / rel) << text;
    };
    CHECK(head_branch(d.path()) == std::nullopt); // no .git

    put("main/.git/HEAD", "ref: refs/heads/feat/v1-2\n");
    CHECK(head_branch(d.path() / "main") == "feat/v1-2");

    // A linked worktree's own HEAD, by an absolute and by a relative gitdir.
    put("main/.git/worktrees/w/HEAD", "ref: refs/heads/lol/w\n");
    put("abs/.git", "gitdir: " + (d.path() / "main/.git/worktrees/w").string() + "\n");
    put("rel/.git", "gitdir: ../main/.git/worktrees/w\n");
    CHECK(head_branch(d.path() / "abs") == "lol/w");
    CHECK(head_branch(d.path() / "rel") == "lol/w");

    put("detached/.git/HEAD", std::string(40, 'a') + "\n");
    CHECK(head_branch(d.path() / "detached") == "");
    put("reftable/.git/HEAD", "ref: refs/heads/.invalid\n");
    CHECK(head_branch(d.path() / "reftable") == std::nullopt);
    put("odd/.git/HEAD", "ref: refs/remotes/origin/main\n");
    CHECK(head_branch(d.path() / "odd") == std::nullopt);
}

TEST_CASE("app: a failing background task is reported once, with its name", "[app]") {
    std::mutex m;
    std::vector<std::string> reports;
    {
        BackgroundTasks tasks{[&](std::string_view name, std::string_view error) {
            const std::scoped_lock lock(m);
            reports.push_back(std::string{name} + ": " + std::string{error});
        }};
        tasks.start("catalog", [](std::stop_token) { return std::string{"503 from provider"}; });
        tasks.start("mcp", [](std::stop_token) { return std::string{}; });
        tasks.join();
    }
    REQUIRE(reports.size() == 1);
    CHECK(reports[0] == "catalog: 503 from provider");
}

TEST_CASE("app: destroying BackgroundTasks stops and joins a long task", "[app][concurrency]") {
    std::atomic<bool> saw_stop{false};
    const auto start = std::chrono::steady_clock::now();
    {
        BackgroundTasks tasks{[](std::string_view, std::string_view) {}};
        tasks.start("maintenance", [&](const std::stop_token& stop) {
            while (!stop.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
            }
            saw_stop = true;
            return std::string{};
        });
    }
    CHECK(saw_stop);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds{5});
}

TEST_CASE("app: join waits for a running task to finish, without asking it to stop",
          "[app][concurrency]") {
    std::atomic<bool> finished{false};
    std::atomic<bool> stopped{false};
    BackgroundTasks tasks{[](std::string_view, std::string_view) {}};
    tasks.start("maintenance", [&](const std::stop_token& stop) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds{300};
        while (std::chrono::steady_clock::now() < end) {
            if (stop.stop_requested()) {
                stopped = true;
                return std::string{};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
        finished = true;
        return std::string{};
    });
    tasks.join();
    CHECK(finished);
    CHECK_FALSE(stopped);
}

TEST_CASE("app: harden_process ignores SIGPIPE and raises the fd limit", "[app]") {
    // Both are put back on every exit: a shard runs many cases in this process.
    const lol::test::ScopedSignal sigpipe(SIGPIPE, SIG_DFL); // the test binary ignores it
    const lol::test::ScopedRlimit nofile(RLIMIT_NOFILE);
    REQUIRE((sigpipe.ok() && nofile.ok()));
    lol::app::harden_process();
    struct sigaction current{};
    REQUIRE(::sigaction(SIGPIPE, nullptr, &current) == 0);
    CHECK(current.sa_handler == SIG_IGN);
    rlimit limit{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit) == 0);
    CHECK(limit.rlim_cur == limit.rlim_max);
}

TEST_CASE("app: a program starts with the open-file limit lol was started with", "[app]") {
    // lol raises its own; a program that walks all its descriptors took seconds over a million.
    const lol::test::ScopedRlimit nofile(RLIMIT_NOFILE, 300);
    REQUIRE(nofile.ok());
    rlimit limit{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit) == 0);
    REQUIRE(limit.rlim_max > 300);

    const struct Own {
        Own() = default;
        Own(const Own&) = delete;
        Own& operator=(const Own&) = delete;
        Own(Own&&) = delete;
        Own& operator=(Own&&) = delete;

        ~Own() { lol::proc::set_open_files(0); } // the other cases of this process
    } own;

    lol::app::harden_process();
    lol::app::harden_process(); // a second call remembers the first one's
    const auto hard =
        limit.rlim_max == RLIM_INFINITY ? "unlimited" : std::to_string(limit.rlim_max);
    const auto wanted = std::format("300 {}\n", hard);
    const std::vector<std::string> argv{"/bin/sh", "-c", "echo $(ulimit -Sn) $(ulimit -Hn)"};

    const auto own_command = lol::app::run_command(argv, "/", 10s); // key commands, git, gh
    REQUIRE(own_command);
    CHECK(own_command->out == wanted);

    boost::asio::io_context io; // the tools, MCP servers, the browser
    const auto tool =
        lol::test::run(io,
                       lol::tools::run_command(
                           {.argv = argv, .cwd = "/", .env = lol::tools::child_environment({})},
                           nullptr,
                           4096,
                           10s));
    REQUIRE(tool);
    CHECK(tool->out == wanted);

    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit) == 0); // lol keeps what it raised
    CHECK(limit.rlim_cur == limit.rlim_max);
}

TEST_CASE("app: a periodic task runs again every period until join stops it",
          "[app][concurrency]") {
    std::atomic<int> rounds{0};
    std::atomic<bool> other_done{false};
    std::mutex m;
    std::vector<std::string> reports;
    BackgroundTasks tasks{[&](std::string_view name, std::string_view error) {
        const std::scoped_lock lock(m);
        reports.push_back(std::format("{}: {}", name, error));
    }};
    tasks.start_periodic("maintenance", 10ms, [&](const std::stop_token&) {
        ++rounds;
        return std::string{"disk full"};
    });
    tasks.start("catalog", [&](const std::stop_token&) {
        std::this_thread::sleep_for(150ms);
        other_done = true;
        return std::string{};
    });
    const auto started = std::chrono::steady_clock::now();
    while (rounds < 3 && std::chrono::steady_clock::now() - started < 5s) {
        std::this_thread::yield();
    }
    tasks.join(); // waits for the catalog, stops the periodic one
    CHECK(other_done);
    CHECK(rounds >= 3);
    CHECK(std::chrono::steady_clock::now() - started < 6s);
    const std::scoped_lock lock(m);
    REQUIRE_FALSE(reports.empty());
    CHECK(reports.front() == "maintenance: disk full"); // each failing round says so
}

TEST_CASE("app: join stops a periodic task in its wait at once", "[app][concurrency]") {
    BackgroundTasks tasks{[](std::string_view, std::string_view) {}};
    std::atomic<int> rounds{0};
    tasks.start_periodic("maintenance", std::chrono::hours{24}, [&](const std::stop_token&) {
        ++rounds;
        return std::string{};
    });
    while (rounds == 0) {
        std::this_thread::sleep_for(1ms);
    }
    const auto started = std::chrono::steady_clock::now();
    tasks.join();
    CHECK(std::chrono::steady_clock::now() - started < 5s); // not the 24 h period
    CHECK(rounds == 1);
}

TEST_CASE("app: a periodic task that waits before its first round has not run when join stops it",
          "[app][concurrency]") {
    std::atomic<int> rounds{0};
    BackgroundTasks tasks([](std::string_view, std::string_view) {});
    tasks.start_periodic(
        "maintenance",
        std::chrono::hours{24},
        [&](const std::stop_token&) {
            ++rounds;
            return std::string{};
        },
        std::chrono::hours{24});
    tasks.join();
    CHECK(rounds == 0);
}

TEST_CASE("app: run_at_low_priority lowers the thread, and only it", "[app]") {
#if defined(__APPLE__)
    qos_class_t lowered = QOS_CLASS_UNSPECIFIED;
    const auto before = ::qos_class_self();
    std::jthread([&] {
        CHECK(lol::app::run_at_low_priority());
        lowered = ::qos_class_self();
    }).join();
    CHECK(lowered == QOS_CLASS_UTILITY);
    CHECK(::qos_class_self() == before); // the caller's own thread is untouched
#else
    int policy = -1;
    int nice = 0;
    std::jthread([&] {
        CHECK(lol::app::run_at_low_priority());
        policy = ::sched_getscheduler(0);
        errno = 0;
        nice = ::getpriority(PRIO_PROCESS, static_cast<id_t>(::gettid()));
    }).join();
    CHECK(policy == SCHED_BATCH);
    CHECK(nice == lol::app::kLowestNice);
    CHECK(::sched_getscheduler(0) == SCHED_OTHER); // the caller's own thread is untouched
#endif
}

TEST_CASE("app: maintenance runs at start and again 24 h later in the same process",
          "[app][store][concurrency]") {
    const lol::store::test::TempDir dir;
    const auto paths = lol::store::test::paths_of(dir);
    lol::store::test::FakeClock clock;
    std::atomic<int> asked{0};
    // Every look at the clock is a day later: each round wins the claim.
    const lol::store::Now days = [&clock, &asked] {
        ++asked;
        return clock.at() + std::chrono::days{asked.load()};
    };
    std::mutex m;
    std::vector<std::string> reports;
    {
        BackgroundTasks tasks{[&](std::string_view, std::string_view error) {
            const std::scoped_lock lock(m);
            reports.emplace_back(error);
        }};
        tasks.start_periodic("maintenance", 20ms, lol::app::maintenance_task(paths, days));
        const auto give_up = std::chrono::steady_clock::now() + 10s;
        auto db = lol::store::Db::open(paths.db()).value();
        std::string first;
        int moves = 0;
        while (moves < 2 && std::chrono::steady_clock::now() < give_up) {
            const auto stamp = lol::store::kv::get(db, "maintenance_at").value().value_or("");
            if (!stamp.empty() && stamp != first) {
                ++moves;
                first = stamp;
            }
            std::this_thread::sleep_for(5ms);
        }
        CHECK(moves == 2);
    }
    const std::scoped_lock lock(m);
    CHECK(reports.empty());
}

TEST_CASE("app: maintenance is a newer lol's once it migrated lol.db", "[app][store]") {
    const lol::store::test::TempDir dir;
    const auto paths = lol::store::test::paths_of(dir);
    REQUIRE(lol::store::Db::open(paths.db()).has_value());
    SQLite::Database raw(paths.db().string(), SQLite::OPEN_READWRITE);
    raw.exec(std::format("PRAGMA user_version = {}", lol::store::schema_version() + 1));
    const lol::store::test::FakeClock clock;
    // Said on the screen of a run that is none the worse for it, every day it goes on.
    CHECK(lol::app::maintenance_task(paths, clock.now())(std::stop_token{}).empty());
    CHECK(raw.execAndGet("SELECT COUNT(*) FROM kv").getInt() == 0); // not even claimed
}

namespace {

double free_share(lol::store::Db& db) {
    const auto free = db.raw().execAndGet("PRAGMA freelist_count").getInt64();
    return static_cast<double>(free) /
           static_cast<double>(db.raw().execAndGet("PRAGMA page_count").getInt64());
}

// 48 MiB kept, 24 MiB freed: a file worth a VACUUM (over 64 MiB), and a VACUUM that rewrites
// 48 MiB. Filled without a WAL and its fsyncs, which only cost time here.
void fill_for_vacuum(const lol::store::Paths& paths) {
    auto db = lol::store::Db::open(paths.db()).value();
    REQUIRE(db.exec("PRAGMA journal_mode = DELETE; PRAGMA synchronous = OFF"));
    REQUIRE(db.exec("CREATE TABLE kept (b BLOB); CREATE TABLE junk (b BLOB)"));
    for (const auto& [table, mib] : {std::pair{"kept", 48}, std::pair{"junk", 24}}) {
        REQUIRE(db.exec(std::format(
            "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < {})"
            " INSERT INTO {} SELECT zeroblob(1048576) FROM n",
            mib,
            table)));
    }
    REQUIRE(db.exec("DROP TABLE junk"));
    REQUIRE(free_share(db) > 0.25);
}

// Starts the day's maintenance and leaves while its round is at the claim, which asks the clock
// first: the clock answers once the exit has told the round to stop. How long the exit took.
std::chrono::steady_clock::duration leave_during_maintenance(const lol::store::Paths& paths) {
    std::atomic<bool> claimed{false};
    std::stop_token told;
    const lol::store::Now now = [&] {
        claimed = true;
        for (int i = 0; i < 1000 && !told.stop_requested(); ++i) { // bounded: 10 s
            std::this_thread::sleep_for(10ms);
        }
        return std::chrono::system_clock::now();
    };
    BackgroundTasks tasks{[](std::string_view, std::string_view) {}};
    tasks.start_periodic("maintenance",
                         std::chrono::hours{24},
                         [&, run = lol::app::maintenance_task(paths, now)](std::stop_token stop) {
                             told = stop;
                             return run(std::move(stop));
                         });
    while (!claimed) {
        std::this_thread::yield();
    }
    const auto started = std::chrono::steady_clock::now();
    tasks.join();
    return std::chrono::steady_clock::now() - started;
}

} // namespace

TEST_CASE("app: exit stops maintenance before its VACUUM, and gives the day back",
          "[app][store][slow]") {
    // Proves: a lol that exits while the day's maintenance runs neither goes on to the VACUUM nor
    // counts the day as done.
    const lol::store::test::TempDir dir;
    const auto paths = lol::store::test::paths_of(dir);
    fill_for_vacuum(paths);
    const auto took = leave_during_maintenance(paths);
    auto db = lol::store::Db::open(paths.db()).value();
    // The free pages are still there. (The generous bound is for a shared box under sanitizers. A
    // VACUUM in flight is the store test's: "a stop interrupts a running VACUUM at once".)
    CHECK(free_share(db) > 0.25);
    CHECK(took < 2s);
    CHECK(db.raw().execAndGet("PRAGMA integrity_check").getString() == "ok");
    CHECK(db.raw().execAndGet("SELECT COUNT(*) FROM kept").getInt() == 48);
    // The day's run was cut short: the next start runs it, not the one 24 h from now.
    lol::store::Maintenance next(db, paths, lol::store::system_now());
    CHECK(next.claim().value());
}

namespace {

// A test's io thread, stopped and joined on every way out (a failed REQUIRE included) before
// anything declared ahead of it goes: declare the client first.
struct IoThread {
    boost::asio::io_context io;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{
        boost::asio::make_work_guard(io)};
    std::jthread runner{[this] { io.run(); }};

    IoThread() = default;
    IoThread(const IoThread&) = delete;
    IoThread& operator=(const IoThread&) = delete;
    IoThread(IoThread&&) = delete;
    IoThread& operator=(IoThread&&) = delete;

    // Lets the context run out of work, and waits for it: what is left on it shows as a hang.
    void drain() {
        work.reset();
        runner.join();
    }

    ~IoThread() {
        work.reset();
        io.stop();
        if (runner.joinable()) {
            runner.join();
        }
    }
};

// Whether `done` says so within 5 s.
bool eventually(const std::function<bool()>& done) {
    const auto give_up = std::chrono::steady_clock::now() + 5s;
    while (!done() && std::chrono::steady_clock::now() < give_up) {
        std::this_thread::sleep_for(1ms);
    }
    return done();
}

} // namespace

TEST_CASE("app: a pre-warm pools a connection that the first request reuses",
          "[app][net][concurrency]") {
    const lol::test::net::FakeServer server([](const lol::test::net::Received&) {
        return lol::test::net::Script{
            lol::test::net::Send{lol::test::net::http_response(200, "ok", {})}};
    });
    lol::net::HttpsClient client; // outlives the io thread below
    IoThread thread;
    auto& io = thread.io;
    {
        const lol::app::Prewarm warm(client, io, server.url());
        REQUIRE(eventually([&] { return warm.ended(); }));
        CHECK(warm.outcome().empty());
    }
    auto answer =
        boost::asio::co_spawn(io, client.request({.url = server.url()}), boost::asio::use_future);
    REQUIRE(answer.get().has_value());
    CHECK(client.stats().connects == 1);
    CHECK(client.stats().reused == 1);
}

TEST_CASE("app: a pre-warm that failed is not tried again while the user types",
          "[app][net][concurrency]") {
    const lol::test::net::FakeResolver dns({}); // a machine without a network
    lol::net::HttpsClient client({.resolver = dns.resolver()});
    std::atomic<int> seconds{0};
    IoThread thread;
    {
        lol::app::Prewarm warm(client, thread.io, "https://api.test/", [&] {
            return std::chrono::seconds{seconds.load()};
        });
        REQUIRE(eventually([&] { return warm.ended(); }));
        CHECK_FALSE(warm.outcome().empty());
        seconds = 60;
        warm.again("https://api.test/");
    }
    thread.drain();
    CHECK(dns.calls("api.test") == 1);
}

TEST_CASE("app: the first request finds its connection open however long the user typed",
          "[app][net][concurrency]") {
    const auto ca = lol::test::net::TestCa::generate();
    const lol::store::test::TempDir dir;
    const lol::test::net::FakeServer server(
        [](const lol::test::net::Received&) {
            return lol::test::net::Script{
                lol::test::net::Send{lol::test::net::http_response(200, "ok", {})}};
        },
        &ca);
    std::atomic<int> seconds{0}; // since boot, for the client and for the pre-warm
    const auto since_boot = [&] { return std::chrono::seconds{seconds.load()}; };
    lol::net::HttpsClient client({.ca_file = ca.write_ca(dir.path()), .since_boot = since_boot});
    IoThread thread;
    lol::app::Prewarm warm(client, thread.io, server.url(), since_boot);
    const auto warmed = [&](std::uint64_t handshakes) {
        return eventually(
            [&] { return client.stats().tls_handshakes == handshakes && warm.ended(); });
    };
    REQUIRE(warmed(1));
    const auto handshakes_inside_a_request = [&] {
        const auto before = client.stats().tls_handshakes;
        auto answer = boost::asio::co_spawn(
            thread.io, client.request({.url = server.url()}), boost::asio::use_future);
        REQUIRE(answer.get().has_value());
        return client.stats().tls_handshakes - before;
    };
    seconds = 20; // the one of the start is of no use any more
    SECTION("no key was pressed since") {
        CHECK(handshakes_inside_a_request() == 1);
    }
    SECTION("a key opens another") {
        warm.again(server.url());
        REQUIRE(warmed(2));
        for (int key = 0; key < 100; ++key) {
            warm.again(server.url());
        }
        seconds = 25;
        warm.again(server.url()); // it is there
        CHECK(handshakes_inside_a_request() == 0);
        CHECK(server.connections() == 2);
    }
}

TEST_CASE("app: the pre-warm goes with the model to another provider", "[app][net][concurrency]") {
    const auto ok = [](const lol::test::net::Received&) {
        return lol::test::net::Script{
            lol::test::net::Send{lol::test::net::http_response(200, "ok", {})}};
    };
    const lol::test::net::FakeServer first(ok);
    const lol::test::net::FakeServer second(ok);
    const lol::test::net::FakeResolver dns({{"down.test", "no address"}});
    std::atomic<int> seconds{100};
    const auto since_boot = [&] { return std::chrono::seconds{seconds.load()}; };
    lol::net::HttpsClient client({.resolver = dns.resolver(), .since_boot = since_boot});
    IoThread thread;
    const bool failed = GENERATE(false, true); // the provider the user leaves, perhaps for that
    lol::app::Prewarm warm(
        client, thread.io, failed ? "http://down.test/" : first.url(), since_boot);
    REQUIRE(eventually([&] { return warm.ended() && (failed || first.connections() == 1); }));
    CHECK(warm.outcome().empty() == !failed);

    warm.again(second.url()); // `/model`, and the next key at once: no 10 s after the other's
    REQUIRE(eventually([&] { return second.connections() == 1 && warm.ended(); }));
    const auto connects = client.stats().connects;
    auto answer = boost::asio::co_spawn(
        thread.io, client.request({.url = second.url()}), boost::asio::use_future);
    REQUIRE(answer.get().has_value());
    CHECK(client.stats().connects == connects);

    seconds = 200; // no connection of before is of use, and the user types on
    warm.again(second.url());
    REQUIRE(eventually([&] { return second.connections() == 2 && warm.ended(); }));
    CHECK(first.connections() == (failed ? 0U : 1U)); // the start's alone
}

TEST_CASE("app: ending the run cancels a pre-warm still in flight", "[app][net][concurrency]") {
    lol::test::net::FakeResolver dns({{"slow.test", "127.0.0.1"}});
    dns.hold("slow.test");
    lol::net::ClientOptions options{.resolver = dns.resolver(), .connect_timeout = 30s};
    lol::net::HttpsClient client(options);
    IoThread thread;
    auto& io = thread.io;
    {
        lol::app::Prewarm warm(client, io, "https://slow.test/");
        dns.wait_for_calls("slow.test", 1); // in its lookup, which never answers
        const auto started = std::chrono::steady_clock::now();
        warm.cancel();
        while (!warm.ended() && std::chrono::steady_clock::now() - started < 5s) {
            std::this_thread::yield();
        }
        CHECK(std::chrono::steady_clock::now() - started < 1s); // not the 30 s connect timeout
        CHECK(warm.ended()); // CHECK, not REQUIRE: a throw here would skip the join below
        CHECK(warm.outcome().contains("cancelled"));
    }
    CHECK(client.stats().connects == 0);
    // Nothing is left on the io_context: it runs out once the guard goes.
    thread.drain();
    // The analyzer loses the resolver std::function moved into the client and calls it leaked;
    // LSan runs this test in the gate (detect_leaks=1) and finds nothing.
} // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)

TEST_CASE("app: maintenance trashes a merged worktree unless a live session works in it",
          "[app][store]") {
    namespace fs = std::filesystem;
    using lol::store::test::git;
    const lol::store::test::TempDir dir;
    const auto paths = lol::store::test::paths_of(dir);
    const auto origin = dir.path() / "origin.git";
    fs::create_directories(origin);
    git(origin, {"init", "-q", "--bare", "-b", "main"});
    const auto repo = lol::store::test::make_repo(dir.path() / "repo");
    git(repo, {"remote", "add", "origin", origin.string()});
    git(repo, {"push", "-q", "-u", "origin", "main"});
    git(repo, {"remote", "set-head", "origin", "main"});
    const auto tree = repo / ".claude" / "worktrees" / "done";
    git(repo, {"worktree", "add", "-q", "-b", "done", tree.string()});
    // Work of its own, merged and on the remote.
    lol::store::test::write_file(tree / "feature.txt", "done\n");
    git(tree, {"add", "feature.txt"});
    git(tree, {"commit", "-q", "-m", "feature"});
    git(repo, {"merge", "-q", "--ff-only", "done"});
    git(repo, {"push", "-q", "origin", "main"});

    auto db = lol::store::Db::open(paths.db()).value();
    lol::store::test::FakeClock clock;
    const auto id =
        lol::store::sessions::create(
            db, {.cwd = (tree / "src").string(), .repo_root = repo.string()}, clock.at())
            .value()
            .id;
    const std::stop_source stop;
    {
        const auto window = lol::store::SessionLock::acquire(paths.locks(), id).value();
        CHECK(lol::app::prune_merged_worktrees(db, paths, stop.get_token()).empty());
        CHECK(fs::exists(tree));
    }
    CHECK(lol::app::prune_merged_worktrees(db, paths, stop.get_token()).empty());
    CHECK_FALSE(fs::exists(tree));
    CHECK(fs::exists(repo / ".claude" / "worktrees" / ".trash"));
}

TEST_CASE("app: why the maintenance's git failed is told without a key", "[app][store]") {
    // Failure first: the last 2,000 bytes of what it said were taken as they were.
    const lol::store::test::TempDir dir;
    const auto paths = lol::store::test::paths_of(dir);
    const auto repo = lol::store::test::make_repo(dir.path() / "repo");
    auto db = lol::store::Db::open(paths.db()).value();
    lol::store::test::FakeClock clock;
    REQUIRE(lol::store::sessions::create(
        db, {.cwd = repo.string(), .repo_root = repo.string()}, clock.at()));
    const auto bin = dir.path() / "bin";
    std::filesystem::create_directories(bin);
    std::ofstream(bin / "git") << std::format(
        "#!/bin/sh\ncase \"$*\" in *'worktree list'*) printf '{}\\n{}' >&2; exit 1;; esac\n"
        "exec '{}' \"$@\"\n",
        lol::test::kWideKey,
        std::string(2000 - (lol::test::kWideKey.size() / 2), '.'),
        lol::tools::find_program("git").string());
    std::filesystem::permissions(bin / "git", std::filesystem::perms::owner_all);
    const auto path = std::format("{}:/usr/bin:/bin", bin.string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    const auto told =
        lol::app::prune_merged_worktrees(db, paths, std::stop_token{}, [&known] { return &known; });
    INFO(told);
    CHECK(told.contains("...."));
    CHECK_FALSE(lol::test::holds_part_of_wide(told));
}
