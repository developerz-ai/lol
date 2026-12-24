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

    void edits(const std::string& text = "int a;\n") {
        write_file(repo_ / "a.cpp", text);
        rig.trees->put("a.cpp", text);
    }

    void runs(std::string_view command, int exit) {
        rig.end("main",
                rig.start("main", "bash", {{"command", command}}),
                std::format("exit={} (3 s)\nok", exit));
    }

    void commits() {
        git_.git(repo_, {"add", "a.cpp"});
        git_.git(repo_, {"commit", "-qm", "a"});
    }

    [[nodiscard]] bool proven() {
        if (!proof_) {
            proof_.emplace(rig.facts, shell_, blocking_.get_executor(), git ? repo_ : fs::path{});
        }
        return wait(proof_->holds(had_));
    }

private:
    template <typename T>
    T wait(asio::awaitable<T> work) {
        io_.restart();
        auto result = asio::co_spawn(io_, std::move(work), asio::use_future);
        io_.run();
        return result.get();
    }

    lol::app::test::TempDir dir_;
    lol::test::ScopedEnv env_{{{"GIT_CONFIG_GLOBAL", "/dev/null"}, {"GIT_CONFIG_NOSYSTEM", "1"}}};
    lol::app::test::GitRunner git_{dir_.path()};
    fs::path repo_ = lol::app::test::make_repo(git_, dir_.path(), false);
    asio::io_context io_; // outlives the pool: the last of offload() may end on a thread of that
    asio::thread_pool blocking_{2};
    lol::app::ProcessShell shell_{blocking_.get_executor()};
    std::optional<lol::guards::UserWork> had_;
    std::optional<lol::app::UncommittedProof> proof_;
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
    SECTION("a red check of older files, that nobody ran again") {
        run.runs("make lint", 2);
        run.edits("int b;\n");
        run.runs("make test", 0);
    }
    SECTION("the result of another gate is hidden") {
        run.runs("make lint | tail -5", 0);
        run.runs("make test", 0);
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
    SECTION("beside a program that is not there") {
        run.runs("python -m pytest", 127);
    }
    SECTION("that was red before the last edit") {
        run.edits("int b;\n");
        run.runs("make test", 2);
        run.edits("int c;\n");
        run.runs("make test", 0);
    }
    CHECK(run.proven());
}

TEST_CASE("proven and uncommitted: the files are read once for the same results", "[app]") {
    // Failure first: with one red lint left standing, every step hashed the tree and asked git.
    Run run;
    run.edits();
    run.runs("make test", 0);
    run.runs("make lint", 1);
    CHECK_FALSE(run.proven());
    const auto reads = run.rig.trees->reads;
    for (int i = 0; i < 5; ++i) {
        CHECK_FALSE(run.proven());
    }
    CHECK(run.rig.trees->reads == reads);

    run.runs("make lint", 0); // another result: asked again
    CHECK(run.proven());
    run.commits();
    run.runs("make test", 0);
    CHECK_FALSE(run.proven());
    run.edits("int b;\n");
    run.runs("make test", 0); // the same words as before, about other files
    run.runs("make lint", 0);
    CHECK(run.proven());
}
