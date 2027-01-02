// lol where no thread or process more may start: a container with --pids-limit, a shared machine.
#include "lol/os/fd.hpp"
#include "lol/os/process.hpp"

#include "support/child.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

TEST_CASE("e2e: lol ends with a reason where it may start no thread", "[e2e][linux]") {
#if defined(__linux__)
    // Failure first: "Resource temporarily unavailable" was all it said, and where a few threads
    // could start it hung without a word (app_runners_test.cpp).
    if (::geteuid() == 0) {
        SKIP("the limit is none for root");
    }
    const ScriptedModel model{"claude-e2e-1"};
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    // Only bash knows -u; 1 is less than this user has already.
    const bool json = GENERATE(false, true);
    const auto ran = run_capture(
        {"/usr/bin/env",
         "bash",
         "-c",
         json ? R"(ulimit -u 1; exec "$0" -p --json hi)" : R"(ulimit -u 1; exec "$0" -p hi)",
         lol_binary().string()},
        repo->root(),
        world.env(),
        20s);
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 1);
    CHECK(ran->err.contains("cannot start a thread: this user or container is at its limit"));
    CHECK(ran->err.contains("fix: end some, or raise it"));
    CHECK(ran->out.contains(R"({"t":"done","exit":1,"report":"cannot start a thread: )") == json);
#else
    SKIP("macOS counts processes alone for RLIMIT_NPROC: no limit here stops a thread");
#endif
}

TEST_CASE("e2e: an output that takes no more is not called a limit of processes", "[e2e]") {
    // Both are EAGAIN. Another program left the pipe non-blocking, and nobody reads it.
    ScriptedModel model{"claude-e2e-1"};
    for (int i = 0; i < 400; ++i) { // more than stdio keeps
        model.also_lists(std::format("claude-e2e-of-a-long-name-{}", i));
    }
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const LolWorld world{(*provider)->base_url()};
    std::array<int, 2> ends{-1, -1};
    REQUIRE(lol::os::pipe2(ends.data(), O_CLOEXEC) == 0);
    const lol::os::Fd unread{ends[0]};
    const lol::os::Fd full{ends[1]};
    REQUIRE(::fcntl(full.get(), F_SETFL, O_NONBLOCK) == 0);
    while (::write(full.get(), "x", 1) == 1) {
    }
    const auto said = world.home() / "stderr";
    auto env = world.env();
    std::vector<char*> envp;
    std::ranges::transform(env, std::back_inserter(envp), [](std::string& e) { return e.data(); });
    envp.push_back(nullptr);
    std::string exe = lol_binary().string();
    std::string models = "models";
    const std::array<char*, 3> argv{exe.data(), models.data(), nullptr};
    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        ::dup2(full.get(), STDOUT_FILENO);
        ::dup2(::open(said.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600), STDERR_FILENO);
        ::execve(exe.c_str(), argv.data(), envp.data());
        ::_exit(127);
    }
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 1);
    std::ifstream in(said);
    const std::string err{std::istreambuf_iterator<char>(in), {}};
    INFO(err);
    CHECK_FALSE(err.empty());
    CHECK_FALSE(err.contains("cannot start a thread"));
}
