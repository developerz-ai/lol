// When main is told to commit what is proven: only while a whole suite passes on the files as they
// are, nothing stands against it, and git says that the run's files are in no commit.
#include "lol/agent/user_work.hpp"
#include "lol/app/shell.hpp"
#include "lol/app/uncommitted_proof.hpp"

#include "support/app_fakes.hpp"
#include "support/process_state.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace fs = std::filesystem;
using lol::app::test::write_file;

// A run in a real repository; the files its checks ran on are the rig's.
class Run {
public:
    lol::app::test::FactsRig rig;
    bool git = true;

    Run() {
        write_file(repo_ / "mine.txt", "the user's\n"); // uncommitted before the run
        had_ = wait(lol::agent::record_user_work(shell_, repo_));
    }

    void edits() {
        write_file(repo_ / "a.cpp", "int a;\n");
        rig.trees->put("a.cpp", "int a;\n");
    }

    void runs(std::string_view command, int exit) {
        rig.end("main",
                rig.start("main", "bash", {{"command", command}}),
                std::format("exit={} (3 s)\nok", exit));
    }

    void commits() { git_.git(repo_, {"add", "a.cpp"}), git_.git(repo_, {"commit", "-qm", "a"}); }

    [[nodiscard]] bool proven() {
        return wait(lol::app::proven_uncommitted(
            rig.facts, shell_, blocking_.get_executor(), git ? repo_ : fs::path{}, had_));
    }

private:
    template <typename T>
    T wait(asio::awaitable<T> work) {
        asio::io_context io;
        auto result = asio::co_spawn(io, std::move(work), asio::use_future);
        io.run();
        return result.get();
    }

    lol::app::test::TempDir dir_;
    lol::test::ScopedEnv env_{{{"GIT_CONFIG_GLOBAL", "/dev/null"}, {"GIT_CONFIG_NOSYSTEM", "1"}}};
    lol::app::test::GitRunner git_{dir_.path()};
    fs::path repo_ = lol::app::test::make_repo(git_, dir_.path(), false);
    asio::thread_pool blocking_{2};
    lol::app::ProcessShell shell_{blocking_.get_executor()};
    std::optional<lol::guards::UserWork> had_;
};

} // namespace

TEST_CASE("proven and uncommitted: never while something speaks against it", "[app]") {
    Run run;
    run.edits();
    SECTION("no check ran") {
    }
    SECTION("the suite is red") {
        run.runs("make test", 1);
    }
    SECTION("a red check stands beside the green one") {
        run.runs("make test", 0);
        run.runs("make lint", 1);
    }
    SECTION("one test out of the suite is no proof") {
        run.runs("pytest tests/test_a.py::test_one", 0);
    }
    SECTION("the files moved on, by whatever hand") {
        run.runs("make test", 0);
        run.rig.trees->put("a.cpp", "by sed -i\n");
    }
    SECTION("nobody knows whether it still holds") {
        run.runs("make test", 0);
        run.rig.trees->fails = "git is not installed";
    }
    SECTION("a commit holds it, and what is left is the user's") {
        run.runs("make test", 0);
        run.commits();
    }
    SECTION("there is no git") {
        run.runs("make test", 0);
        run.git = false;
    }
    CHECK_FALSE(run.proven());
}

TEST_CASE("proven and uncommitted: a green suite on files that no commit holds", "[app]") {
    Run run;
    run.edits();
    run.runs("make test", 0);
    SECTION("alone") {
    }
    SECTION("beside a program that is not there, and a red check of older files") {
        run.runs("python -m pytest", 127);
    }
    CHECK(run.proven());
    run.commits();
    CHECK_FALSE(run.proven());
}
