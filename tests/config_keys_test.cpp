#include "lol/config/env_profile.hpp"
#include "lol/config/keys.hpp"

#include "support/config_fakes.hpp"
#include "support/temp_dir.hpp"
#include <poll.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using lol::config::Code;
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

    CHECK(keys.resolve("literal-key").value() == "literal-key");
    CHECK(keys.resolve("$MAR_KEY").value() == "mar_live_from_env");
    CHECK(keys.resolve("!pass show mar").value() == "secret-from-pass");
    CHECK(keys.resolve("! pass show mar ").value() == "secret-from-pass");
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

// True once `pid` has exited, waiting at most 10 s on its pidfd: the group kill is immediate, the
// bound only allows for a loaded machine. Nothing is ever signalled by the test: the helpers are
// finite (`sleep 60`), so a regression leaves no process for long, and a reused pid is never
// killed.
bool exits_soon(pid_t pid) {
    const int fd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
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
    const auto argv = run("tr '\\0' ' ' < /proc/$$/cmdline; : marker-4711");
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
