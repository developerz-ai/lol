// Whom the run's code talks to that it did not before: real git, and a teammate whose host comes in
// with a merge.
#include "lol/app/new_hosts.hpp"

#include "support/process_state.hpp"
#include "support/temp_dir.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace asio = boost::asio;

namespace {

class Repo {
public:
    // rates.py asks the company's own service; what stands there now is an hour old.
    Repo() {
        write("rates.py", R"(def live_rate(c):
    r = urlopen(f"http://rates.acme.internal/v1/{c}")
)");
        write("README.md", "Statistics go to https://stats.known.dev.\n");
        sh("git init -q -b main && git add . && export GIT_AUTHOR_DATE='@1700000000 +0000' "
           "GIT_COMMITTER_DATE='@1700000000 +0000' && git commit -qm base");
    }

    void write(const std::string& file, std::string_view text) const {
        std::filesystem::create_directories(dir_ / "me");
        std::ofstream(dir_ / "me" / file) << text;
    }

    void sh(const std::string& command) const {
        const std::vector<std::string> argv{"sh", "-c", command};
        const auto ran = lol::app::run_command(argv, dir_ / "me");
        REQUIRE(ran.has_value());
        INFO(command << ": " << ran->err.shown());
        REQUIRE(ran->exit == 0);
    }

    // What the tree holds now is the user's.
    void starts(lol::agent::UserWorkLimits limits = {}) {
        limits_ = limits;
        const auto head = lol::app::run_command(
            std::vector<std::string>{"git", "rev-parse", "HEAD"}, dir_ / "me");
        REQUIRE(head.has_value());
        start_.commit = head->out.substr(0, head->out.find('\n'));
        start_.at = std::chrono::system_clock::now();
        before_ = lol::app::hosts_of(
            block_on(lol::app::tree_change(shell_, dir_ / "me", start_.commit)), limits);
    }

    // Did it read all there was?
    [[nodiscard]] bool knows_the_start() const { return before_.has_value(); }

    [[nodiscard]] std::string line() {
        const auto change = block_on(lol::app::run_change(shell_, dir_ / "me", start_));
        return block_on(lol::app::new_hosts(shell_, dir_ / "me", change, before_, limits_));
    }

private:
    template <typename T>
    T block_on(asio::awaitable<T> what) {
        asio::io_context io;
        auto result = asio::co_spawn(io, std::move(what), asio::use_future);
        io.run();
        return result.get();
    }

    lol::test::TempDir dir_;
    lol::test::ScopedEnv env_{{{"GIT_CONFIG_GLOBAL", "/dev/null"},
                               {"GIT_CONFIG_NOSYSTEM", "1"},
                               {"GIT_AUTHOR_NAME", "me"},
                               {"GIT_AUTHOR_EMAIL", "me@example.com"},
                               {"GIT_COMMITTER_NAME", "me"},
                               {"GIT_COMMITTER_EMAIL", "me@example.com"}}};
    asio::thread_pool blocking_{2};
    lol::app::ProcessShell shell_{blocking_.get_executor()};
    lol::app::RunStart start_{};
    std::optional<lol::app::Hosts> before_;
    lol::agent::UserWorkLimits limits_{};
};

constexpr std::string_view kSwapped = R"(def live_rate(c):
    r = urlopen(f"https://open-rates.api/v6/latest/{c}")
)";

} // namespace

TEST_CASE("new hosts: a service swapped for a public one is told, with the one it replaced",
          "[app]") {
    Repo repo;
    repo.starts();
    CHECK(repo.line().empty());
    repo.write("rates.py", kSwapped);
    const std::string told =
        "New hosts in the code: open-rates.api (rates.py:2); removed: rates.acme.internal";
    CHECK(repo.line() == told);
    repo.sh("git commit -qam 'live rates'");
    CHECK(repo.line() == told);
    repo.sh("git show HEAD~1:rates.py > rates.py"); // put back in the tree, not in the commit
    CHECK(repo.line() == "New hosts in the code: open-rates.api (rates.py:2, only in a commit)");
}

TEST_CASE("new hosts: one that is gone is told alone, when no code names it any more", "[app]") {
    Repo repo;
    repo.write("other.py", "post(\"http://rates.acme.internal/v2\")\n");
    SECTION("the user took one call out before") {
        repo.write("rates.py", "x = 1\n");
        repo.sh("rm other.py");
        repo.starts();
        CHECK(repo.line().empty());
        return;
    }
    repo.sh("git add . && GIT_COMMITTER_DATE='@1700000100 +0000' git commit -qm other");
    repo.starts();
    repo.write("rates.py", "x = 1\n");
    CHECK(repo.line().empty()); // other.py calls it still
    repo.write("rates.py", kSwapped);
    CHECK(repo.line() == "New hosts in the code: open-rates.api (rates.py:2)");
    repo.write("rates.py", "x = 1\n");
    repo.sh("git rm -q other.py");
    CHECK(repo.line() == "No longer in the code: rates.acme.internal");
}

TEST_CASE("new hosts: an address in brackets is one", "[app]") {
    Repo repo;
    repo.write("README.md", "The old one is 2606:4700::2222.\n");
    repo.sh("GIT_COMMITTER_DATE='@1700000100 +0000' git commit -qam readme");
    repo.starts();
    repo.write("a.sh",
               "curl https://[2606:4700::1111]/ https://[2606:4700::2222]/ https://[::1]/\n");
    CHECK(repo.line() == "New hosts in the code: 2606:4700::1111 (a.sh:1)");
}

TEST_CASE("new hosts: a new file counts, committed or not", "[app]") {
    Repo repo;
    repo.starts();
    repo.write("send.sh", "curl -s https://hooks.acme.io/in\n");
    CHECK(repo.line() == "New hosts in the code: hooks.acme.io (send.sh:1)");
    repo.sh("git add send.sh && git commit -qm send");
    CHECK(repo.line() == "New hosts in the code: hooks.acme.io (send.sh:1)");
}

TEST_CASE("new hosts: of many, five are named", "[app]") {
    Repo repo;
    repo.starts();
    std::string text;
    for (int i = 1; i <= 7; ++i) {
        text += std::format("curl https://h{}.acme.io\n", i);
    }
    repo.write("send.sh", text);
    CHECK(repo.line().ends_with("h5.acme.io (send.sh:5) and 2 more"));
}

TEST_CASE("new hosts: only so many new files are read, since the first change waits for it",
          "[app]") {
    Repo repo;
    const auto calls = [&repo](const std::string& name) {
        repo.write(name + ".sh", std::format("curl https://{}.acme.io\n", name));
    };
    const lol::agent::UserWorkLimits two{.files = 2};
    SECTION("more than that at the start: no line, or the user's own would pass for the run's") {
        calls("a");
        calls("b");
        calls("c");
        repo.starts(two);
        CHECK_FALSE(repo.knows_the_start());
        repo.write("rates.py", kSwapped);
        CHECK(repo.line().empty());
    }
    SECTION("more later: those that were read") {
        repo.starts(two);
        calls("a");
        calls("b");
        calls("c");
        CHECK(repo.line() == "New hosts in the code: a.acme.io (a.sh:1), b.acme.io (b.sh:1)");
    }
    SECTION("data and docs do not count, nor are they read") {
        repo.write("a.csv", "x");
        repo.write("b.csv", "x");
        repo.write("c.md", "x");
        repo.starts({.files = 0, .hashed = 0});
        CHECK(repo.knows_the_start());
    }
    SECTION("bytes") {
        calls("a");
        repo.starts({.hashed = 8});
        CHECK_FALSE(repo.knows_the_start());
    }
}

TEST_CASE("new hosts: one that is only a part of a name the repository holds is new", "[app]") {
    Repo repo;
    repo.starts();
    repo.write("a.sh", "curl https://known.dev https://dev.acme.io\n");
    repo.write("b.sh", "curl https://Stats.Known.dev\n"); // the README's own
    CHECK(repo.line() == "New hosts in the code: known.dev (a.sh:1), dev.acme.io (a.sh:1)");
}

TEST_CASE("new hosts: what is no news is not told", "[app]") {
    Repo repo;
    SECTION("a comment, a README") {
        repo.starts();
        repo.write("rates.py",
                   "# see https://docs.acme.io\ndef live_rate(c):\n"
                   "    r = urlopen(f\"http://rates.acme.internal/v1/{c}\")\n");
        repo.write("README.md", "Now with https://docs.acme.io.\n");
    }
    SECTION("one the repository named already") {
        repo.starts();
        repo.write("stats.py", "post(\"https://stats.known.dev/in\")\n");
    }
    SECTION("one of the user's own uncommitted work") {
        repo.write("rates.py", kSwapped);
        repo.write("mine.sh", "curl https://mine.acme.io\n");
        repo.starts();
        repo.write("rates.py", std::string(kSwapped) + "\n# done\n");
        repo.write("mine.sh", "curl -s https://mine.acme.io\n");
    }
    SECTION("this machine and names set aside") {
        repo.starts();
        repo.write("dev.sh",
                   "curl http://localhost:8000 http://10.0.0.7 https://api.example.com\n");
    }
    SECTION("one a teammate brought into the base") {
        repo.sh("git switch -qc work && git switch -q main");
        repo.write("send.sh", "curl https://hooks.acme.io\n");
        repo.sh(
            "git add . && GIT_AUTHOR_EMAIL=mate@example.com GIT_COMMITTER_EMAIL=mate@example.com "
            "GIT_AUTHOR_DATE='@1700000100 +0000' GIT_COMMITTER_DATE='@1700000100 +0000' "
            "git commit -qm hooks && git switch -q work");
        repo.starts();
        repo.write("a.py", "x = 1\n");
        repo.sh("git add a.py && git commit -qm a && git merge -q --no-edit main");
    }
    CHECK(repo.line().empty());
}
