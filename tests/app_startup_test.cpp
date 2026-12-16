#include "lol/app/startup.hpp"

#include <sys/resource.h>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <mutex>
#include <thread>

using lol::app::BackgroundTasks;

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
    struct sigaction before{};
    rlimit limit_before{};
    REQUIRE(::sigaction(SIGPIPE, nullptr, &before) == 0);
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit_before) == 0);

    lol::app::harden_process();
    struct sigaction current{};
    REQUIRE(::sigaction(SIGPIPE, nullptr, &current) == 0);
    CHECK(current.sa_handler == SIG_IGN);
    rlimit limit{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit) == 0);
    CHECK(limit.rlim_cur == limit.rlim_max);

    // Leave the test process as it was.
    ::sigaction(SIGPIPE, &before, nullptr);
    ::setrlimit(RLIMIT_NOFILE, &limit_before);
}
