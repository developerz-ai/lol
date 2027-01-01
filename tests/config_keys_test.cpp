#include "lol/config/env_profile.hpp"
#include "lol/config/keys.hpp"
#include "lol/os/process.hpp"

#include "support/config_fakes.hpp"
#include "support/temp_dir.hpp"
#include <poll.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <semaphore>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using lol::config::Code;
using lol::config::Error;
using lol::config::KeyResolver;
using lol::config::test::FakeEnv;
using lol::config::test::FakeRunner;
using lol::config::test::ScopedEnv;

TEST_CASE("keys: an unset $VAR is an error naming the variable and the fix", "[config][keys]") {
    KeyResolver keys{FakeEnv{}.lookup(), FakeRunner{}.runner()};
    const auto key = keys.resolve("$MAR_KEY");
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().code == Code::missing_key);
    CHECK_THAT(key.error().message, ContainsSubstring("$MAR_KEY"));
    CHECK(key.error().fix == "export MAR_KEY=…");
}

TEST_CASE("keys: a failing or silent !command is an error", "[config][keys]") {
    FakeRunner runner;
    runner.on("echo", "  \n");
    KeyResolver keys{FakeEnv{}.lookup(), runner.runner()};
    CHECK(keys.resolve("!missing").error().code == Code::command_failed);
    const auto silent = keys.resolve("!echo");
    REQUIRE_FALSE(silent.has_value());
    CHECK_THAT(silent.error().message, ContainsSubstring("printed nothing"));
    CHECK(keys.resolved_values().empty());
}

TEST_CASE("keys: a refused command key is fetched again, once for all who ask", "[config][keys]") {
    FakeRunner runner;
    runner.on("token", "first-token-1\n");
    KeyResolver keys{FakeEnv{}.lookup(), runner.runner()};
    REQUIRE(keys.resolve("!token").value() == "first-token-1");
    runner.on("token", "second-token-2\n");
    CHECK(keys.renew("!token", "first-token-1").value() == "second-token-2");
    // At once, not with the next resolve(): the scrubber reads it before the key is used anywhere.
    CHECK(keys.resolved_values() == std::vector<std::string>{"first-token-1", "second-token-2"});
    CHECK(keys.renew("!token", "first-token-1").value() == "second-token-2");
    CHECK(runner.runs() == 2);
    CHECK(keys.resolve("!token").value() == "second-token-2");
    CHECK(keys.resolved_values() == std::vector<std::string>{"first-token-1", "second-token-2"});
    CHECK_FALSE(keys.renew("a-literal", "a-literal").has_value());
    CHECK_FALSE(keys.renew("$VAR", "x").has_value());
}

TEST_CASE("keys: literal, env and command keys resolve; commands run once", "[config][keys]") {
    FakeEnv env;
    env.set("MAR_KEY", "mar_live_from_env");
    FakeRunner runner;
    runner.on("pass show mar", "secret-from-pass\n");
    KeyResolver keys{env.lookup(), runner.runner()};

    CHECK(keys.runs_command("! pass show mar "));
    CHECK_FALSE(keys.runs_command("literal-key"));
    CHECK_FALSE(keys.runs_command("$MAR_KEY"));
    CHECK(keys.resolve("literal-key").value() == "literal-key");
    CHECK(keys.resolve("$MAR_KEY").value() == "mar_live_from_env");
    CHECK(keys.resolve("!pass show mar").value() == "secret-from-pass");
    CHECK(keys.resolve("! pass show mar ").value() == "secret-from-pass");
    CHECK_FALSE(keys.runs_command("!pass show mar"));
    CHECK_FALSE(keys.runs_command("!pass show mar", "an-older-one"));
    CHECK(keys.runs_command("!pass show mar", "secret-from-pass"));
    CHECK(runner.runs() == 1);
    CHECK(keys.resolved_values() ==
          std::vector<std::string>{"literal-key", "mar_live_from_env", "secret-from-pass"});
}

TEST_CASE("keys: concurrent resolves run a command once", "[config][keys][concurrency]") {
    FakeRunner runner;
    runner.on("pass show mar", "s3cret");
    KeyResolver keys{FakeEnv{}.lookup(), runner.runner()};
    std::atomic<int> right = 0; // Catch2 assertions are for the test's own thread
    std::vector<std::jthread> threads;
    threads.reserve(8);
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&] { right += keys.resolve("!pass show mar") == "s3cret" ? 1 : 0; });
    }
    threads.clear();
    CHECK(right == 8);
    CHECK(runner.runs() == 1);
}

TEST_CASE("keys: a command without another key runs once for all who wait for it",
          "[config][keys][concurrency]") {
    // Failure first: each caller ran it anew, one after the other, and one that hangs held the last
    // of them for as many timeouts.
    std::atomic<int> runs = 0;
    KeyResolver keys{FakeEnv{}.lookup(), [&](std::string_view) {
                         ++runs;
                         std::this_thread::sleep_for(std::chrono::milliseconds{20});
                         return "the-same-key";
                     }};
    REQUIRE(keys.resolve("!token").value() == "the-same-key");
    // Who comes after the run asks anew, as it should, so on a busy machine a round may show
    // nothing: one that does is enough.
    bool shared = false;
    std::atomic<int> right = 0;
    int asked = 0;
    for (int round = 0; round < 50 && !shared; ++round) {
        asked += 4;
        const int before = runs;
        std::vector<std::jthread> threads;
        for (int i = 0; i < 4; ++i) {
            threads.emplace_back(
                [&] { right += keys.renew("!token", "the-same-key") == "the-same-key" ? 1 : 0; });
        }
        threads.clear();
        shared = runs - before == 1;
    }
    CHECK(shared);
    CHECK(right == asked);
}

TEST_CASE("keys: a key that is known is given while its command runs again",
          "[config][keys][concurrency]") {
    // Failure first: a config read again waited for a command that hangs.
    std::atomic<int> runs = 0;
    std::binary_semaphore hangs{0};
    std::binary_semaphore let_go{0};
    std::atomic<bool> let = false;
    std::atomic<bool> renewed = false;
    KeyResolver keys{FakeEnv{}.lookup(), [&](std::string_view) {
                         if (++runs > 1) {
                             hangs.release();
                             let = let_go.try_acquire_for(std::chrono::seconds{10});
                         }
                         return std::format("key-number-{}", runs.load());
                     }};
    REQUIRE(keys.resolve("!token").value() == "key-number-1");
    {
        const std::jthread renews(
            [&] { renewed = keys.renew("!token", "key-number-1") == "key-number-2"; });
        hangs.acquire();
        CHECK(keys.resolve("!token").value() == "key-number-1");
        let_go.release();
    }
    CHECK(let);
    CHECK(renewed);
    CHECK(keys.resolve("!token").value() == "key-number-2");
    CHECK(runs == 2);
}

TEST_CASE("keys: no command is started once lol stops", "[config][keys]") {
    std::stop_source stop;
    stop.request_stop();
    int started = 0;
    const auto run = lol::config::shell_runner({.started = [&](pid_t) { ++started; }, .ended = {}},
                                               std::chrono::seconds{30},
                                               stop.get_token());
    const auto queued = run("echo a-key");
    REQUIRE_FALSE(queued.has_value());
    CHECK_THAT(queued.error().message, ContainsSubstring("stopped"));
    CHECK(started == 0);
}

TEST_CASE("keys: a command still running is ended when lol stops", "[config][keys]") {
    std::stop_source stop;
    const auto run =
        lol::config::shell_runner({.started = [&](pid_t) { stop.request_stop(); }, .ended = {}},
                                  std::chrono::seconds{30},
                                  stop.get_token());
    const auto ended = run("sleep 8; echo late"); // succeeds when nothing ends it
    REQUIRE_FALSE(ended.has_value());
    CHECK_THAT(ended.error().message, ContainsSubstring("stopped"));
}

TEST_CASE("keys: the real shell runner reports exit codes and captures stdout", "[config][keys]") {
    const auto run = lol::config::shell_runner();
    const auto failed = run("exit 3");
    REQUIRE_FALSE(failed.has_value());
    CHECK_THAT(failed.error().message, ContainsSubstring("exited 3"));

    const auto killed = run("kill -9 $$");
    REQUIRE_FALSE(killed.has_value());
    CHECK_THAT(killed.error().message, ContainsSubstring("signal 9"));

    const auto noisy = run("head -c 70000 /dev/zero");
    REQUIRE_FALSE(noisy.has_value());
    CHECK_THAT(noisy.error().message, ContainsSubstring("64 KiB"));

    CHECK(run("printf 'k-1\\n'; echo oops >&2").value() == "k-1\n");
}

TEST_CASE("keys: a failing command's error never shows the command", "[config][keys]") {
    const auto run = lol::config::shell_runner();
    const auto failed = run("echo fake-credential-123 >/dev/null; exit 1");
    REQUIRE_FALSE(failed.has_value());
    CHECK_THAT(failed.error().message, !ContainsSubstring("fake-credential-123"));
    CHECK_THAT(failed.error().fix, !ContainsSubstring("fake-credential-123"));
}

namespace {

// The pid a key command wrote to `file`.
pid_t read_pid(const std::filesystem::path& file) {
    std::ifstream in{file};
    pid_t pid = 0;
    in >> pid;
    return pid;
}

// True once `pid` has exited, waiting at most 10 s on os::exit_fd: the group kill is immediate, the
// bound only allows for a loaded machine. Nothing is ever signalled by the test: the helpers are
// finite (`sleep 60`), so a regression leaves no process for long, and a reused pid is never
// killed.
bool exits_soon(pid_t pid) {
    const int fd = lol::os::exit_fd(pid);
    if (fd < 0) {
        return errno == ESRCH; // already gone
    }
    pollfd exited{.fd = fd, .events = POLLIN, .revents = 0};
    const bool gone = ::poll(&exited, 1, 10'000) == 1;
    ::close(fd);
    return gone;
}

} // namespace

TEST_CASE("keys: a command that hangs times out and its whole group is killed", "[config][keys]") {
    const lol::test::TempDir dir;
    const auto pid_file = (dir.path() / "helper.pid").string();
    // Proves: past its deadline a command is an error that says so, and the kill reaches its whole
    // group (the helper's pid). No wall-clock assertion: each command succeeds after 8 s, so a
    // deadline that never fires, or a longer one than asked for (the 30 s default), gives the
    // wrong result, not a slow test.
    using namespace std::chrono_literals;
    // On a stalled box the short deadline may end the shell before it has a helper: that says
    // nothing about the group, so only then the command gets more time.
    pid_t helper = 0;
    for (auto deadline = 200ms; helper <= 0 && deadline <= 5s; deadline *= 5) {
        // Keeps stdout open and writes nothing in time; the helper keeps it open too.
        const auto hung = lol::config::shell_runner({}, deadline)(
            std::format("sleep 60 & echo $! > '{}'; sleep 8; echo late", pid_file));
        REQUIRE_FALSE(hung.has_value());
        CHECK_THAT(hung.error().message, ContainsSubstring("did not finish"));
        helper = read_pid(pid_file);
    }
    REQUIRE(helper > 0);
    CHECK(exits_soon(helper));
    // Closes stdout, then outlives the deadline. The marker says that it had closed it by then; a
    // shell too slow for that gets more time, as above.
    const auto closed = dir.path() / "closed";
    for (auto deadline = 200ms; !std::filesystem::exists(closed) && deadline <= 5s; deadline *= 5) {
        const auto silent = lol::config::shell_runner({}, deadline)(
            std::format("exec >/dev/null; : > '{}'; sleep 8", closed.string()));
        REQUIRE_FALSE(silent.has_value());
        CHECK_THAT(silent.error().message, ContainsSubstring("did not finish"));
    }
    CHECK(std::filesystem::exists(closed));
}

TEST_CASE("keys: a background helper neither blocks the key nor outlives it", "[config][keys]") {
    const lol::test::TempDir dir;
    const auto pid_file = (dir.path() / "helper.pid").string();
    // A runner that waited for the helper would hit its deadline long before the helper ends and
    // return an error instead of the key: ordering, not wall time.
    const auto run = lol::config::shell_runner({}, std::chrono::seconds{30});
    const auto key = run(std::format("sleep 60 & echo $! > '{}'; echo k-2", pid_file));
    REQUIRE(key.has_value());
    CHECK(*key == "k-2\n");
    const auto helper = read_pid(pid_file);
    REQUIRE(helper > 0);
    CHECK(exits_soon(helper));
}

TEST_CASE("keys: the command never appears in a process's argv", "[config][keys]") {
    const auto run = lol::config::shell_runner();
    // The shell prints its own argv; the marker is only in the command text.
    const auto argv = run("ps -o args= -p $$; : marker-4711");
    REQUIRE(argv.has_value());
    CHECK(argv->find("marker-4711") == std::string::npos);
    CHECK(argv->starts_with("sh -c"));
    // Nor is it left in the environment of what the command runs.
    CHECK(run("printenv LOL_KEY_COMMAND || echo unset").value() == "unset\n");
}

TEST_CASE("keys: the command never reaches a child's environment, whatever lol inherited",
          "[config][keys]") {
    // A shell variable inherited as exported keeps its export flag when assigned: the command
    // text must not ride on one.
    const ScopedEnv c{"c", "inherited"};
    const ScopedEnv cmd{"cmd", "inherited"};
    const ScopedEnv script{"script", "inherited"};
    REQUIRE((c.ok() && cmd.ok() && script.ok()));
    const auto run = lol::config::shell_runner();
    const auto seen = run("env | grep -c marker-4712 || :; : marker-4712");
    REQUIRE(seen.has_value());
    CHECK(*seen == "0\n");
}

TEST_CASE("keys: a failed command is retried by the next resolve", "[config][keys]") {
    FakeRunner runner;
    KeyResolver keys{FakeEnv{}.lookup(), runner.runner()};
    CHECK_FALSE(keys.resolve("!pass show mar").has_value());
    runner.on("pass show mar", "s3cret");
    CHECK(keys.resolve("!pass show mar").value() == "s3cret");
    CHECK(keys.resolve("!pass show mar").value() == "s3cret");
    CHECK(runner.runs() == 2);
}

TEST_CASE("keys: a command that took too long is not waited for twice in a row", "[config][keys]") {
    std::atomic<int> runs{0};
    const auto slow = [&runs](std::string_view) -> std::expected<std::string, Error> {
        ++runs;
        return std::unexpected(
            Error{.code = Code::timed_out, .message = "did not finish", .fix = {}});
    };
    KeyResolver keys{FakeEnv{}.lookup(), slow};
    CHECK(keys.runs_command("!op read x"));
    CHECK_FALSE(keys.resolve("!op read x").has_value());
    const auto again = keys.resolve("!op read x");
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().message == "did not finish");
    CHECK_FALSE(keys.renew("!op read x", "").has_value());
    CHECK(runs == 1);
    CHECK_FALSE(keys.runs_command("!op read x"));
    // Once it has rested it may have a chance: an agent was unlocked meanwhile.
    KeyResolver soon{FakeEnv{}.lookup(), slow, std::chrono::milliseconds{0}};
    CHECK_FALSE(soon.resolve("!op read x").has_value());
    CHECK_FALSE(soon.resolve("!op read x").has_value());
    CHECK(runs == 3);
}

TEST_CASE("env profile: nothing set means no providers", "[config][env]") {
    CHECK(lol::config::env_providers(FakeEnv{}.lookup()).empty());
    // A base URL or token alone is not a provider.
    FakeEnv partial;
    partial.set("ANTHROPIC_BASE_URL", "https://proxy.example.com").set("OPENAI_BASE_URL", "x");
    CHECK(lol::config::env_providers(partial.lookup()).empty());
}

TEST_CASE("env profile: each known variable becomes an env.<name> provider", "[config][env]") {
    FakeEnv env;
    env.set("ANTHROPIC_BASE_URL", "https://proxy.example.com")
        .set("ANTHROPIC_AUTH_TOKEN", "t")
        .set("OPENAI_API_KEY", "o")
        .set("OPENAI_BASE_URL", "http://localhost:8000/v1")
        .set("OPENROUTER_API_KEY", "r")
        .set("ZAI_API_KEY", "z");
    const auto providers = lol::config::env_providers(env.lookup());
    REQUIRE(providers.size() == 4);
    CHECK(providers[0].name == "env.anthropic");
    CHECK(providers[0].profile == "env");
    CHECK(providers[0].url == "https://proxy.example.com");
    CHECK(providers[0].key == "$ANTHROPIC_AUTH_TOKEN");
    CHECK(providers[1].name == "env.openai");
    CHECK(providers[1].url == "http://localhost:8000/v1");
    CHECK(providers[2].name == "env.openrouter");
    CHECK(providers[2].key == "$OPENROUTER_API_KEY");
    CHECK(providers[3].name == "env.zai");

    FakeEnv api_key;
    api_key.set("ANTHROPIC_API_KEY", "a").set("ANTHROPIC_AUTH_TOKEN", "t");
    const auto anthropic = lol::config::env_providers(api_key.lookup());
    REQUIRE(anthropic.size() == 1);
    CHECK(anthropic[0].url == "https://api.anthropic.com");
    CHECK(anthropic[0].key == "$ANTHROPIC_API_KEY");
}

TEST_CASE("env profile: an auth token goes as Bearer, an API key as x-api-key", "[config][env]") {
    CHECK_FALSE(lol::config::sends_bearer("$ANTHROPIC_API_KEY"));
    CHECK_FALSE(lol::config::sends_bearer("$OPENROUTER_API_KEY"));
    CHECK_FALSE(lol::config::sends_bearer("ANTHROPIC_AUTH_TOKEN")); // a literal key
    CHECK(lol::config::sends_bearer("$ANTHROPIC_AUTH_TOKEN"));
}

TEST_CASE("env profile: a variable the config already uses adds no duplicate", "[config][env]") {
    FakeEnv env;
    env.set("OPENROUTER_API_KEY", "r").set("ZAI_API_KEY", "z");
    lol::config::Config config;
    config.providers.push_back({.name = "openrouter",
                                .profile = "",
                                .url = "https://openrouter.ai/api/v1",
                                .key = "$OPENROUTER_API_KEY"});
    const auto all = lol::config::all_providers(config, env.lookup());
    REQUIRE(all.size() == 2);
    CHECK(all[0].name == "openrouter");
    CHECK(all[1].name == "env.zai");
}
