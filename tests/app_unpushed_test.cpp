// The commits a run did not push: real git, and a bare repository as its remote.
#include "lol/app/unpushed.hpp"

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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::app::says_not_to_push;

namespace {
namespace asio = boost::asio;

// `me`, a clone of the bare `origin` beside it, with one commit that is in both.
class Repo {
public:
    Repo() {
        std::filesystem::create_directories(dir_ / "me");
        sh("git init -q --bare -b main ../origin && git init -q -b main && "
           "git remote add origin ../origin && git commit -q --allow-empty -m base "
           "--date='@1700000000 +0000' && git push -q origin main");
        start_.commit = out("git rev-parse HEAD");
        start_.at = std::chrono::system_clock::now();
    }

    void sh(const std::string& command) const { (void)out(command); }

    [[nodiscard]] std::string out(const std::string& command) const {
        const std::vector<std::string> argv{"sh", "-c", command};
        const auto ran = lol::app::run_command(argv, dir_ / "me");
        REQUIRE(ran.has_value());
        INFO(command << ": " << ran->err.shown());
        REQUIRE(ran->exit == 0);
        return ran->out.substr(0, ran->out.find('\n'));
    }

    // The run commits; its short name.
    [[nodiscard]] std::string commit() const {
        sh("git commit -q --allow-empty -m work");
        return out("git rev-parse --short HEAD");
    }

    void landed(std::string head) { start_.landed.push_back(std::move(head)); }

    [[nodiscard]] std::string line() {
        io_.restart();
        auto result = asio::co_spawn(
            io_, lol::app::not_pushed(shell_, dir_ / "me", start_), asio::use_future);
        io_.run();
        return result.get();
    }

    // What is only here of `branch`, whose pull request is at `head`.
    [[nodiscard]] std::vector<std::string> only_here(std::string branch, std::string head) {
        io_.restart();
        auto result = asio::co_spawn(
            io_,
            lol::app::only_here(shell_, dir_ / "me", std::move(branch), std::move(head)),
            asio::use_future);
        io_.run();
        return result.get();
    }

private:
    lol::test::TempDir dir_;
    lol::test::ScopedEnv env_{{{"GIT_CONFIG_GLOBAL", "/dev/null"},
                               {"GIT_CONFIG_NOSYSTEM", "1"},
                               {"GIT_AUTHOR_NAME", "me"},
                               {"GIT_AUTHOR_EMAIL", "me@example.com"},
                               {"GIT_COMMITTER_NAME", "me"},
                               {"GIT_COMMITTER_EMAIL", "me@example.com"}}};
    asio::io_context io_; // outlives the pool
    asio::thread_pool blocking_{2};
    lol::app::ProcessShell shell_{blocking_.get_executor()};
    lol::app::RunStart start_{};
};

} // namespace

TEST_CASE("unpushed: a commit of the run that no remote has is told until it is pushed", "[app]") {
    Repo repo;
    CHECK(repo.line().empty()); // it made none
    const auto first = repo.commit();
    CHECK(repo.line() == std::format("Committed, not pushed: {} (main, origin).", first));
    repo.sh("git push -q origin main");
    CHECK(repo.line().empty());
    repo.sh("git switch -q -c feat/x");
    const auto second = repo.commit();
    const auto third = repo.commit();
    CHECK(repo.line() ==
          std::format("Committed, not pushed: {}, {} (feat/x, origin).", third, second));
    repo.sh("git switch -q --detach");
    CHECK(repo.line() == std::format("Committed, not pushed: {}, {} (origin).", third, second));
}

TEST_CASE("unpushed: without a remote there is nowhere to push to", "[app]") {
    Repo repo;
    repo.sh("git remote remove origin");
    (void)repo.commit();
    CHECK(repo.line().empty());
}

// As `git clone --depth 1` and `--single-branch` leave it: only `main` has a remote-tracking
// branch.
TEST_CASE("unpushed: where a push leaves no trace nothing is said to have stayed", "[app]") {
    Repo repo;
    repo.sh("git config remote.origin.fetch '+refs/heads/main:refs/remotes/origin/main'");
    const auto first = repo.commit();
    CHECK(repo.line() == std::format("Committed, not pushed: {} (main, origin).", first));
    repo.sh("git push -q origin main");
    repo.sh("git switch -q -c feat/x");
    (void)repo.commit();
    repo.sh("git push -q -u origin HEAD");
    CHECK(repo.line().empty());
    repo.sh("git switch -q --detach");
    CHECK(repo.line().empty());
    repo.sh("git switch -q main && git config --unset-all remote.origin.fetch");
    (void)repo.commit();
    CHECK(repo.line().empty());
    repo.sh("git config remote.origin.fetch '+refs/heads/*:refs/remotes/origin/*'");
    CHECK_FALSE(repo.line().empty());
    repo.sh("git remote add -t main fork ../origin"); // it may have gone there
    repo.sh("git switch -q feat/x && git push -q origin :feat/x");
    CHECK(repo.line().empty());
}

TEST_CASE("unpushed: a pull request whose head the forge made was pushed as well", "[app]") {
    Repo repo;
    repo.sh("git switch -q -c feat/x");
    (void)repo.commit();
    repo.sh("git push -q origin feat/x && git push -q origin :feat/x"); // merged, and pruned
    REQUIRE_FALSE(repo.line().empty());
    SECTION("`Update branch`: this checkout never had it") {
        repo.landed("0000000000000000000000000000000000000001");
    }
    SECTION("nobody told which it was") {
        repo.landed("");
    }
    CHECK(repo.line().empty());
}

TEST_CASE("unpushed: a pull request that landed was pushed, though its branch is gone", "[app]") {
    Repo repo;
    repo.sh("git switch -q -c feat/x");
    (void)repo.commit();
    const auto head = repo.out("git rev-parse HEAD");
    repo.sh("git push -q origin feat/x && git push -q origin :feat/x");
    REQUIRE_FALSE(repo.line().empty());
    repo.landed(head);
    CHECK(repo.line().empty());
    const auto later = repo.commit();
    CHECK(repo.line() == std::format("Committed, not pushed: {} (feat/x, origin).", later));
}

TEST_CASE("unpushed: a commit that a pull request's branch has only here is found", "[app]") {
    Repo repo;
    repo.sh("git switch -q -c feat/x && echo 1 > fee && git add fee && git commit -q -m fee && "
            "git push -q origin feat/x && git switch -q main");
    const auto head = repo.out("git rev-parse feat/x");
    CHECK(repo.only_here("feat/x", head).empty());
    // A worker's, in another worktree; what it did not commit is its own business.
    repo.sh("git worktree add -q .claude/worktrees/wt feat/x && cd .claude/worktrees/wt && echo 2 "
            "> fee && "
            "git commit -q -a -m 'fix the fee' && echo 3 > fee");
    const auto fix = repo.out("git rev-parse --short feat/x") + " fix the fee";
    CHECK(repo.only_here("feat/x", head) == std::vector{fix});
    // The forge's own merge commit on top, which never came here.
    const std::string update(40, 'a');
    CHECK(repo.only_here("feat/x", update) == std::vector{fix});
    repo.sh("git push -q origin feat/x");
    CHECK(repo.only_here("feat/x", update).empty());
    CHECK(repo.only_here("feat/x", repo.out("git rev-parse feat/x")).empty());
}

TEST_CASE("unpushed: a branch that git cannot tell about holds nothing back", "[app]") {
    Repo repo;
    CHECK(repo.only_here("feat/x", std::string(40, 'a')).empty()); // no such branch
    CHECK(repo.only_here("$(touch ../owned)", std::string(40, 'a')).empty());
    repo.sh("test ! -e ../owned");
    // Never pushed under this name from here, and the pull request's head is not here either.
    repo.sh("git switch -q -c feat/x && git commit -q --allow-empty -m work");
    CHECK(repo.only_here("feat/x", std::string(40, 'a')).empty());
    CHECK(repo.only_here("feat/x", "").empty());
    CHECK(repo.only_here("feat/x", repo.out("git rev-parse main")).size() == 1);
}

TEST_CASE("unpushed: what a rebase on the forge or a merge of the base left here is no work lost",
          "[app]") {
    Repo repo;
    repo.sh("git switch -q -c feat/x && echo 1 > fee && git add fee && git commit -q -m fee && "
            "git push -q origin feat/x");
    repo.sh("git switch -q main && echo 1 > other && git add other && git commit -q -m other && "
            "git push -q origin main");
    repo.sh("git switch -q --detach main && git cherry-pick feat/x >/dev/null && "
            "git push -q -f origin HEAD:feat/x");
    const auto head = repo.out("git rev-parse HEAD");
    CHECK(repo.only_here("feat/x", head).empty());
    repo.sh("git switch -q feat/x && git merge -q --no-edit main");
    CHECK(repo.only_here("feat/x", head).empty());
    const auto later = repo.commit();
    CHECK(repo.only_here("feat/x", head) == std::vector{later + " work"});
}

TEST_CASE("unpushed: a merge that somebody resolved by hand is work", "[app]") {
    Repo repo;
    repo.sh(
        "git switch -q -c feat/x && echo ours > fee && git add fee && git commit -q -m fee && "
        "git push -q origin feat/x && git switch -q main && echo theirs > fee && git add fee && "
        "git commit -q -m other && git push -q origin main && git switch -q feat/x");
    const auto head = repo.out("git rev-parse HEAD");
    repo.sh("! git merge -q main >/dev/null 2>&1 && echo both > fee && git add fee && "
            "git commit -q -m 'merge main'");
    const auto merge = repo.out("git rev-parse --short HEAD") + " merge main";
    CHECK(repo.only_here("feat/x", head) == std::vector{merge});
    repo.sh("git push -q origin feat/x");
    CHECK(repo.only_here("feat/x", head).empty());
}

TEST_CASE("unpushed: the user's word that nothing is to be pushed is heard", "[app]") {
    for (const std::string_view said : {"fix the fee, but don't push",
                                        "Fix it. Do NOT push!",
                                        "commit it, no push",
                                        "commit without pushing anything",
                                        "don't push to main, commit here",
                                        "commit it (no push)",
                                        "commit, but don't push it yet",
                                        "don't push yet",
                                        "no push\nand keep the tests as they are"}) {
        CAPTURE(said);
        CHECK(says_not_to_push(said));
    }
    for (const std::string_view said : {"fix the push notifications and push it",
                                        "no push notifications arrive: fix it",
                                        "users cannot push to the queue, fix it",
                                        "the worker did not push to origin, fix it",
                                        "it does not push the tag",
                                        "I could not push. Why?"}) {
        CAPTURE(said);
        CHECK_FALSE(says_not_to_push(said));
    }
}
