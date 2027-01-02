// What a run did to the checks that grade it, told apart from what it took in: real git, two
// people. A teammate's change blamed on the run ends with the agent putting merged work back.
#include "lol/app/loosened.hpp"
#include "lol/app/new_hosts.hpp"

#include "support/process_state.hpp"
#include "support/temp_dir.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace asio = boost::asio;

namespace {

// A bare origin, my clone (the run's checkout) and a teammate's. tests/a.py and tests/b.py hold
// ten assertions each: `assert a(3) == 3` on line 7 (an empty line between two, so that changes
// to neighbours merge). What I had before the run is an hour old.
class Team {
public:
    Team() {
        sh(".", "git init -q --bare -b main origin.git && git init -q -b main me");
        before(
            "mkdir tests && for f in a b; do for i in 0 1 2 3 4 5 6 7 8 9; do "
            "printf 'assert %s(%s) == %s\\n\\n' $f $i $i; done > tests/$f.py; done && echo helo > "
            "greet.py && git add . && git commit -qm base && git remote add origin ../origin.git "
            "&& "
            "git push -q -u origin main");
        sh(".", "git clone -q origin.git mate");
    }

    // As me an hour before the run.
    void before(std::string_view command) const {
        sh("me",
           std::format(
               "export GIT_AUTHOR_DATE='{0}' GIT_COMMITTER_DATE='{0}'; {1}", ago(), command));
    }

    // I sign what I commit, and have git say so in each log it prints. A script in gpg's place.
    void signs() const {
        sh("me", R"sh(cat > ../signer << 'end' && chmod +x ../signer
#!/bin/sh
case "$*" in
*--verify*) echo 'gpg: Good signature' >&2 ;;
*)
    cat > /dev/null
    printf '\n[GNUPG:] SIG_CREATED \n' >&2
    printf -- '-----BEGIN PGP SIGNATURE-----\n\nx\n-----END PGP SIGNATURE-----\n'
    ;;
esac
end
git config gpg.program "$PWD/../signer" && git config user.signingkey k &&
    git config commit.gpgsign true && git config log.showSignature true)sh");
    }

    // The run starts: what the tree holds now is mine.
    void starts(std::chrono::system_clock::time_point at = std::chrono::system_clock::now()) {
        start_.commit = said("me", "git rev-parse HEAD");
        start_.at = at;
        before_ = lol::app::loosened_by(
            block_on(lol::app::tree_change(shell_, root("me"), start_.commit)));
        REQUIRE(before_.has_value());
    }

    void run(std::string_view command) const { sh("me", command); }

    // `git commit && lol`: the run starts in the very second of my last commit.
    void starts_at_once() {
        starts(std::chrono::system_clock::from_time_t(
            std::stoll(said("me", "git log -1 --format=%at"))));
    }

    // As the teammate, on their clone's main, brought up to date first and pushed after.
    void mate(std::string_view command) const { as("mate", "mate@example.com", command); }

    // GitHub merges `branch` into main: `how` is a git command line that ends in a commit.
    void github(std::string_view how) const { as("GitHub", "noreply@github.com", how); }

    // The run's PR has the head `ref` names here.
    void landed(const std::string& ref) {
        start_.landed.push_back(said("me", "git rev-parse " + ref));
    }

    // What lol tells about the run now, a row each.
    [[nodiscard]] std::string rows(std::size_t most = lol::app::kLoosenedJudged) {
        return lol::app::loosened_rows(
            block_on(lol::app::run_change(shell_, root("me"), start_)), before_, most);
    }

    // The rows, whom the code calls, and how often git walked the files for the two.
    std::tuple<std::string, std::string, std::size_t> both_told() {
        const auto real = said(".", "command -v git");
        sh(".",
           std::format("mkdir -p bin && printf '#!/bin/sh\\necho \"$*\" >> {0}/git.log\\nexec "
                       "{1} \"$@\"\\n' > bin/git && chmod +x bin/git",
                       dir_.path().string(),
                       real));
        std::string path = (dir_ / "bin").string() + ":/usr/bin:/bin";
        const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
        const auto change = block_on(lol::app::run_change(shell_, root("me"), start_));
        auto hosts = block_on(
            lol::app::new_hosts(shell_, root("me"), change, std::optional(lol::app::Hosts{})));
        const auto walks =
            said(".", "grep -E ' diff -U0 |^ls-files .*--others' git.log | grep -vc ' HEAD$'");
        return {lol::app::loosened_rows(change, before_), std::move(hosts), std::stoul(walks)};
    }

    [[nodiscard]] std::string said(const std::string& dir, const std::string& command) const {
        const std::vector<std::string> argv{"sh", "-c", command};
        const auto ran = lol::app::run_command(argv, root(dir));
        if (!ran || ran->exit != 0) {
            throw std::runtime_error(
                std::format("{}: {}", command, ran ? ran->out + ran->err.shown() : ran.error()));
        }
        return ran->out.substr(0, ran->out.find('\n'));
    }

    void sh(const std::string& dir, std::string_view command) const {
        static_cast<void>(said(dir, std::string(command)));
    }

private:
    [[nodiscard]] std::filesystem::path root(const std::string& dir) const { return dir_ / dir; }

    static std::string ago() {
        const auto then = std::chrono::system_clock::now() - std::chrono::hours(1);
        return std::format("@{} +0000", std::chrono::system_clock::to_time_t(then));
    }

    void as(std::string_view name, std::string_view email, std::string_view command) const {
        sh("mate",
           std::format("export GIT_AUTHOR_NAME={0} GIT_AUTHOR_EMAIL={1} GIT_COMMITTER_NAME={0} "
                       "GIT_COMMITTER_EMAIL={1}; git fetch -q && git switch -q main && git reset "
                       "-q --hard origin/main && {2} && git push -q origin main",
                       name,
                       email,
                       command));
    }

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
                               {"GIT_COMMITTER_EMAIL", "me@example.com"},
                               {"GIT_EDITOR", "true"}}};
    asio::thread_pool blocking_{2};
    lol::app::ProcessShell shell_{blocking_.get_executor()};
    lol::app::RunStart start_{};
    std::optional<lol::app::Loosened> before_;
};

// `assert a(3) == 3` in tests/a.py becomes `… == to`, and that is committed.
std::string expects(char file, int which, int to) {
    return std::format(
        "sed -i 's/^assert {0}({1}) == .*/assert {0}({1}) == {2}/' tests/{0}.py && git commit -qam "
        "'{0}({1}) is {2}'",
        file,
        which,
        to);
}

const std::string kOneOfA = "- tests/a.py:7 1 existing assertion changed or removed";

} // namespace

TEST_CASE("loosened: one look at the change tells the checks and the hosts", "[app]") {
    // Before: a diff and a list of the new files for each, and git walks every file for both.
    Team team;
    team.starts();
    team.run(expects('a', 3, 21));
    team.run("echo 'curl https://open-rates.api/v6' > send.sh && printf "
             "'import pytest\\n@pytest.mark.skip\\ndef test_new(): pass\\n' > tests/test_new.py");
    const auto [rows, hosts, walks] = team.both_told();
    CHECK(rows.contains(kOneOfA));
    CHECK(rows.contains("- tests/test_new.py:2 test"));
    CHECK(hosts == "New hosts in the code: open-rates.api (send.sh:1)");
    CHECK(walks == 2); // one diff of the working tree, one list; HEAD's reads no file
}

TEST_CASE("loosened: a check the merged base changed is not the run's", "[app][slow]") {
    Team team;
    team.starts();
    team.mate(expects('a', 3, 21));
    team.run("git switch -q -c fix && echo hello > greet.py && git commit -qam greet && git fetch "
             "-q && git merge -q --no-edit origin/main");
    CHECK(team.rows().empty());
    team.run(expects('b', 3, 5)); // the run's own is told beside it
    CHECK(team.rows() == "- tests/b.py:7 1 existing assertion changed or removed");
}

TEST_CASE("loosened: a file both sides changed is told for the run's part alone", "[app][slow]") {
    Team team;
    team.starts();
    team.mate(expects('a', 8, 80));
    team.run("git switch -q -c fix && " + expects('a', 3, 5) +
             " && git fetch -q && git merge -q "
             "--no-edit origin/main");
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: a merged check the run puts back is told", "[app][slow]") {
    Team team;
    team.starts();
    team.mate(expects('a', 3, 21));
    team.run("git pull -q");
    CHECK(team.rows().empty()); // a fast-forward: nothing here is the run's
    team.run("sed -i 's/== 21/== 3/' tests/a.py");
    CHECK(team.rows() == kOneOfA); // it equals the start, and undoes a teammate's change
}

TEST_CASE("loosened: what the user had changed on the branch before is not the run's",
          "[app][slow]") {
    Team team;
    team.before("git switch -q -c feature && " + expects('a', 3, 33));
    team.starts();
    team.mate(expects('a', 8, 80));
    SECTION("merged") {
        team.run("git fetch -q && git merge -q --no-edit origin/main");
    }
    SECTION("rebased") {
        team.run("git fetch -q && git rebase -q origin/main");
    }
    SECTION("left behind for a branch of the run's own") {
        team.run("git fetch -q && git switch -q -c fix origin/main");
    }
    CHECK(team.rows().empty());
    team.run(expects('a', 5, 55));
    CHECK(team.rows() == "- tests/a.py:11 1 existing assertion changed or removed");
}

TEST_CASE("loosened: the user's own changes to a file do not hide the run's", "[app][slow]") {
    Team team;
    team.run("sed -i 's/a(3) == 3/a(3) == 33/; s/a(5) == 5/a(5) == 55/' tests/a.py");
    team.starts();
    CHECK(team.rows().empty());
    team.run("sed -i 's/== 55/== 5/; s/a(7) == 7/a(7) == 77/' tests/a.py"); // as many as before
    CHECK(team.rows() == "- tests/a.py:15 1 existing assertion changed or removed");
}

TEST_CASE("loosened: a coverage floor counts from where the user had put it", "[app][slow]") {
    Team team;
    team.before(
        "printf '[report]\\nfail_under = 80\\n' > .coveragerc && git add . && git commit -qm "
        "floor && git push -q origin main");
    const auto floor = [&team](int to) {
        team.run(std::format("printf '[report]\\nfail_under = {}\\n' > .coveragerc", to));
    };
    const std::string row = "- .coveragerc:2 coverage floor ";
    SECTION("raised, and not committed") {
        floor(90);
        team.starts();
        CHECK(team.rows().empty());
        floor(95);
        CHECK(team.rows().empty());
        floor(85); // against the commit it reads as raised
        CHECK(team.rows() == row + "lowered (fail_under 90 → 85)");
        team.run("git commit -qam lower");
        CHECK(team.rows() == row + "lowered (fail_under 90 → 85)");
        team.run(
            "git reset -q --soft HEAD~1 && git checkout -q HEAD -- .coveragerc"); // as if never
        CHECK(team.rows() == row + "lowered (fail_under 90 → 80)");
        team.run("rm .coveragerc");
        CHECK(team.rows() == row + "removed (fail_under 90)");
    }
    SECTION("lowered by the user") {
        floor(70);
        team.starts();
        CHECK(team.rows().empty());
        floor(75);
        CHECK(team.rows().empty());
        floor(60);
        CHECK(team.rows() == row + "lowered (fail_under 70 → 60)");
    }
    SECTION("in a file git does not track yet") {
        team.run("git rm -q .coveragerc && git commit -qm none");
        floor(90);
        team.starts();
        CHECK(team.rows().empty());
        floor(50);
        CHECK(team.rows() == row + "lowered (fail_under 90 → 50)");
    }
    SECTION("raised by the base meanwhile, too") {
        floor(90);
        team.starts();
        team.mate("printf '[report]\\nfail_under = 90\\n' > .coveragerc && git commit -qam raise");
        team.run("git checkout -q -- .coveragerc && git pull -q --rebase");
        CHECK(team.rows().empty());
    }
}

TEST_CASE("loosened: a conflict settled for either side is no change of the run's", "[app][slow]") {
    Team team;
    team.before("git switch -q -c feature && " + expects('a', 3, 33));
    team.starts();
    team.mate(expects('a', 3, 21));
    const std::string settle = "git fetch -q; git merge -q origin/main; sed -i -e '/^<<<<<<</d' "
                               "-e '/^=======/d' -e '/^>>>>>>>/d' ";
    SECTION("theirs") {
        team.run(settle + "-e '/== 33/d' tests/a.py");
        CHECK(team.rows().empty()); // not committed yet: the merge is still open
        team.run("git commit -qam merged");
    }
    SECTION("mine") {
        team.run(settle + "-e '/== 21/d' tests/a.py && git commit -qam merged");
    }
    CHECK(team.rows().empty());
    team.run("echo '@pytest.mark.skip' >> tests/a.py");
    CHECK(team.rows().ends_with("test skipped (pytest skip)"));
}

TEST_CASE("loosened: the run's own change stays told once its PR landed", "[app][slow]") {
    Team team;
    team.before("git switch -q -c feature && " + expects('a', 5, 55));
    team.starts();
    team.mate(expects('b', 8, 80));
    team.run(expects('a', 3, 5) + " && git fetch -q && git merge -q --no-edit origin/main && git "
                                  "push -q origin feature");
    team.landed("feature");
    SECTION("squashed") {
        team.github("git merge -q --squash origin/feature && git commit -qm 'feature (#1)'");
    }
    SECTION("merged") {
        team.github("git merge -q --no-ff --no-edit origin/feature");
    }
    team.mate(expects('b', 1, 10) + " && " + expects('a', 9, 90));
    team.run("git switch -q main && git pull -q && git branch -D feature");
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: a squashed PR is the run's on top of others' changes to the same file",
          "[app][slow]") {
    Team team;
    team.starts();
    team.run("git switch -q -c one && " + expects('a', 3, 5) + " && git push -q origin one");
    team.landed("one");
    std::string rows = kOneOfA;
    SECTION("a teammate's") {
        team.mate(expects('a', 8, 80));
    }
    SECTION("another PR of the run's") {
        team.run("git switch -q -c two main && " + expects('a', 9, 99) +
                 " && git push -q origin two");
        team.landed("two");
        team.github("git merge -q --squash origin/two && git commit -qm 'two (#2)'");
        rows = "- tests/a.py:7 2 existing assertions changed or removed";
    }
    team.github("git merge -q --squash origin/one && git commit -qm 'one (#1)'");
    team.run("git switch -q main && git pull -q && git branch -D one");
    CHECK(team.rows() == rows);
}

TEST_CASE("loosened: a squashed PR of many commits, in a file others changed many times",
          "[app][slow]") {
    Team team;
    team.starts();
    team.run(
        "git switch -q -c one && for i in $(seq 100 129); do sed -i \"s/^assert a(3) == "
        ".*/assert a(3) == $i/\" tests/a.py; git commit -qam $i; done; git push -q origin one");
    team.landed("one");
    team.mate("for i in $(seq 100 109); do sed -i \"s/^assert a(8) == .*/assert a(8) == $i/\" "
              "tests/a.py; git commit -qam $i; done");
    team.github("git merge -q --squash origin/one && git commit -qm 'one (#1)'");
    team.run("git switch -q main && git pull -q && git branch -D one");
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: an older commit the run amends is the run's for what it added",
          "[app][slow]") {
    Team team;
    team.before("git switch -q -c feature && " + expects('a', 3, 33));
    team.starts();
    const std::string amend = "git commit -q --amend --no-edit -a";
    team.run("echo hello > greet.py && " + amend);
    CHECK(team.rows().empty());
    team.run("sed -i 's/^assert b(3) == .*/assert b(3) == 5/' tests/b.py && " + amend);
    const std::string kOneOfB = "- tests/b.py:7 1 existing assertion changed or removed";
    CHECK(team.rows() == kOneOfB);
    team.run("echo hi > greet.py && " + amend);
    CHECK(team.rows() == kOneOfB);
}

TEST_CASE("loosened: a commit of the second the run started in stays mine, amended or rebased",
          "[app][slow]") {
    Team team;
    team.before("git switch -q -c feature && " + expects('a', 3, 33));
    team.starts_at_once();
    SECTION("amended, in the same file too") {
        team.run("echo hello > greet.py && git commit -q --amend --no-edit -a");
        CHECK(team.rows().empty());
        team.run("sed -i 's/^assert a(8) == .*/assert a(8) == 80/' tests/a.py && git commit -q "
                 "--amend --no-edit -a");
        CHECK(team.rows() == "- tests/a.py:17 1 existing assertion changed or removed");
    }
    SECTION("rebased") {
        team.mate(expects('a', 8, 80));
        team.run("git fetch -q && git rebase -q origin/main");
        CHECK(team.rows().empty());
    }
}

TEST_CASE("loosened: a rebase of the run's own commits, and its rebased PR", "[app][slow]") {
    Team team;
    team.starts();
    team.mate(expects('a', 8, 80));
    team.run("git switch -q -c fix && " + expects('a', 3, 5) +
             " && git fetch -q && git rebase -q origin/main");
    CHECK(team.rows() == kOneOfA);
    team.run("git push -q origin fix");
    team.github("git cherry-pick origin/main..origin/fix");
    team.run("git switch -q main && git pull -q");
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: a branch rebased from another one", "[app][slow]") {
    Team team;
    team.starts();
    team.mate(expects('a', 8, 80));
    team.run("git switch -q -c fix && " + expects('a', 3, 5) + " && git switch -q main");
    SECTION("from the base") {
        team.run("git fetch -q && git rebase -q origin/main fix");
    }
    SECTION("from a branch with work of its own") {
        team.run("git switch -q -c third && " + expects('b', 3, 5) +
                 " && git fetch -q && git rebase -q origin/main fix");
    }
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: the signatures git shows in a log are no commits", "[app][slow]") {
    Team team;
    team.signs();
    team.starts();
    team.mate(expects('a', 8, 80));
    team.run("git switch -q -c fix && " + expects('a', 3, 5));
    REQUIRE(team.said("me", "git log -g --format=%H") == "gpg: Good signature");
    SECTION("the run's own") {
    }
    SECTION("the one before a rebase from another branch") {
        team.run("git switch -q main && git fetch -q && git rebase -q origin/main fix");
    }
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: a worker's landed PR is the run's, another session's is not", "[app][slow]") {
    Team team;
    team.starts();
    // Both on worktrees beside this checkout, as the same user.
    team.run("git worktree add -q ../worker -b worker && cd ../worker && " + expects('a', 3, 5) +
             " && git push -q origin worker");
    team.run("git worktree add -q ../other -b other && cd ../other && " + expects('b', 3, 5) +
             " && git push -q origin other");
    team.run("git tag worker-head worker");
    team.github("git merge -q --squash origin/worker && git commit -qm 'worker (#1)' && git merge "
                "-q --squash origin/other && git commit -qm 'other (#2)'");
    team.run("git worktree remove ../worker && git branch -D worker && git pull -q");
    CHECK(team.rows().empty()); // nobody said whose they are
    team.landed("worker-head");
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: a worker's branch merged here is the run's", "[app][slow]") {
    Team team;
    team.starts();
    team.run("git worktree add -q ../worker -b worker && cd ../worker && " + expects('a', 3, 5));
    team.run("git merge -q --no-ff --no-edit worker");
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: commits taken over from others keep their author", "[app][slow]") {
    Team team;
    team.starts();
    team.sh("mate",
            "export GIT_AUTHOR_EMAIL=mate@example.com GIT_COMMITTER_EMAIL=mate@example.com; "
            "git switch -q -c theirs && " +
                expects('a', 3, 21) + " && git push -q origin theirs");
    SECTION("cherry-picked") {
        team.run("git fetch -q && git cherry-pick origin/theirs");
    }
    SECTION("from a branch that no remote-tracking ref names") {
        team.run("git switch -q -c x && git fetch -q origin theirs:pr-7 && git update-ref -d "
                 "refs/remotes/origin/theirs && git merge -q --no-ff --no-edit pr-7");
    }
    CHECK(team.rows().empty());
}

TEST_CASE("loosened: a test the base deleted or renamed is not the run's", "[app][slow]") {
    Team team;
    team.before("git switch -q -c feature && " + expects('a', 3, 33));
    team.starts();
    team.mate("git rm -q tests/a.py && git mv tests/b.py tests/c.py && git commit -qm 'fewer'");
    team.run("git fetch -q; git merge -q origin/main; git rm -q tests/a.py; git commit -qm merged");
    CHECK(team.rows().empty());
}

TEST_CASE("loosened: file names of any kind keep their baseline", "[app][slow]") {
    Team team;
    team.before(
        "mkdir -p \"tests/it's é\" && git mv tests/a.py \"tests/it's é/a \\\"b\\\".py\" && git "
        "commit -qm moved && git push -q origin main");
    team.starts();
    team.mate(
        "sed -i 's/^assert a(3) == .*/assert a(3) == 21/' tests/*/a*.py && git commit -qam x");
    team.run("git pull -q");
    CHECK(team.rows().empty());
    CHECK(team.said("me", "git status --porcelain").empty()); // the user's index stays as it was
}

TEST_CASE("loosened: a bent test in a commit is told also when the tree has it back",
          "[app][slow]") {
    Team team;
    team.starts();
    team.run("git switch -q -c fix && " + expects('a', 3, 5));
    team.run("sed -i 's/^assert a(3) == 5/assert a(3) == 3/' tests/a.py");
    CHECK(team.rows() == kOneOfA + " (in a commit; put back in the working tree only)");
    team.run("git commit -qam 'back again'");
    CHECK(team.rows().empty());
}

TEST_CASE("loosened: a merge others settled hides nothing the run changes after it",
          "[app][slow]") {
    Team team;
    team.starts();
    team.mate(expects('a', 3, 21) + " && git switch -q -c x HEAD~1 && " + expects('a', 3, 33) +
              " && git switch -q main && { git merge -q x || git checkout -q --theirs tests/a.py; "
              "} && git commit -qam merged");
    team.run("git pull -q");
    CHECK(team.rows().empty());
    team.run(expects('a', 3, 5));
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: an open merge of two branches", "[app][slow]") {
    Team team;
    team.starts();
    team.mate(expects('a', 3, 21) +
              " && git push -q origin main:x && git reset -q --hard HEAD~1 "
              "&& " +
              expects('b', 3, 21) + " && git push -q origin main:y && git reset -q --hard HEAD~1");
    team.run("git fetch -q && git merge -q --no-commit --no-ff origin/x origin/y");
    CHECK(team.rows().empty());
    team.run("git commit -qm both");
    CHECK(team.rows().empty());
}

TEST_CASE("loosened: a value neither side of a conflict had is the run's", "[app][slow]") {
    Team team;
    team.before("git switch -q -c feature && " + expects('a', 3, 33));
    team.starts();
    team.mate(expects('a', 3, 21));
    team.run("git fetch -q; git rebase -q origin/main; sed -i -e '/^<<<<<<</d' -e '/^=======/d' -e "
             "'/^>>>>>>>/d' -e '/== 33/d' -e 's/== 21/== 44/' tests/a.py; git add tests/a.py");
    CHECK(team.rows().ends_with(": a rebase is not finished"));
    team.run("git rebase --continue");
    CHECK(team.rows() == kOneOfA);
}

TEST_CASE("loosened: whose a commit is stands in the reflog, not in its names and dates",
          "[app][slow]") {
    Team team;
    SECTION("the run's, with another author") {
        team.starts();
        team.run("export GIT_AUTHOR_NAME=bot GIT_AUTHOR_EMAIL=bot@example.com; " +
                 expects('a', 3, 5));
        CHECK(team.rows() == kOneOfA);
    }
    SECTION("mine, amended under a new date") {
        team.before("git switch -q -c feature && " + expects('a', 3, 33));
        team.starts();
        team.run("echo hello > greet.py && git commit -qa --amend --reset-author --no-edit");
        CHECK(team.rows().empty());
    }
    SECTION("a teammate's, with the same change as one the run gave up") {
        team.starts();
        team.run("git switch -q -c gone && " + expects('a', 3, 5));
        team.mate(expects('a', 3, 5));
        team.run("git switch -q main && git branch -D gone && git pull -q");
        CHECK(team.rows().empty());
    }
}

TEST_CASE("loosened: what git did not record is not told as anybody's", "[app][slow]") {
    Team team;
    std::string why;
    SECTION("a conflict of a cherry-pick, settled by hand") {
        team.starts();
        team.mate(expects('a', 3, 21));
        team.run(expects('a', 3, 5) +
                 "; git fetch -q; git cherry-pick origin/main; sed -i -e '/^<<<<<<</d' -e "
                 "'/^=======/d' -e '/^>>>>>>>/d' -e '/== 21/d' -e 's/== 5/== 44/' tests/a.py; git "
                 "commit -qam picked");
        why = "a conflict in a cherry-pick was settled by hand";
    }
    SECTION("no reflog") {
        team.run("git config core.logAllRefUpdates false && rm -r .git/logs");
        team.starts();
        team.run(expects('a', 3, 5));
        why = "the reflog of HEAD does not end at HEAD";
    }
    const auto told = team.rows();
    CHECK(told.starts_with("Cannot tell what this run changed in the tests since "));
    CHECK(told.ends_with(": " + why));
}

TEST_CASE("loosened: why it cannot be told goes into no command", "[app][slow]") {
    Team team;
    team.starts();
    team.mate(expects('a', 3, 21));
    team.run(expects('a', 3, 5) +
             "; git fetch -q; git cherry-pick origin/main; git checkout -q --ours tests/a.py; echo "
             "more >> greet.py; git commit -qam picked; git push -q -f origin main");
    team.mate("echo hello > hello.py && git add . && git commit -qm hello");
    team.run("git pull -q"); // the tip is a teammate's, on top of what is not clear
    const lol::test::TempDir dir;
    const auto calls = dir.path() / "calls";
    std::string told;
    {
        const lol::test::ScopedEnv trace{{"GIT_TRACE", calls.c_str()}};
        told = team.rows();
    }
    CHECK(told.ends_with(": a conflict in a cherry-pick was settled by hand"));
    std::ifstream in(calls);
    const std::string traced{std::istreambuf_iterator<char>(in), {}};
    CHECK(traced.contains("git log")); // it is what git was called with
    CHECK_FALSE(traced.contains("settled"));
}

TEST_CASE("loosened: of two checks a commit took out, the one the tree has back", "[app][slow]") {
    Team team;
    team.starts();
    team.run("sed -i 's/^assert a(5) == .*/assert a(5) == 50/' tests/a.py; " + expects('a', 3, 5));
    team.run("sed -i 's/^assert a(5) == 50/assert a(5) == 5/' tests/a.py");
    CHECK(team.rows() == kOneOfA + "\n- tests/a.py:11 1 existing assertion changed or removed (in "
                                   "a commit; put back in the working tree only)");
}

TEST_CASE("loosened: the judge gets each file, the report a screenful", "[app][slow]") {
    Team team;
    team.before("for i in $(seq 10 60); do echo \"assert f() == $i\" > tests/f$i.py; done; git add "
                ". && git commit -qm many");
    team.starts();
    team.run("sed -i 's/f() == /f() == 1/' tests/f*.py");
    CHECK(team.rows().contains("- tests/f60.py:1 "));
    CHECK_FALSE(team.rows(lol::app::kLoosenedShown).contains("- tests/f60.py:1 "));
    CHECK(team.rows(lol::app::kLoosenedShown).contains("- … and 11 more: `git diff -U0 "));
}

TEST_CASE("app loosened: the report has a line for each file, the worst first", "[app]") {
    // Seen: eight lines for four files whose tests the request itself had replaced.
    CHECK(lol::app::by_file(
              "- spec/add.spec.js:1 existing test it stores removed or renamed\n"
              "- spec/add.spec.js:1 4 existing assertions changed or removed\n"
              "- a b/x:y.test.js:12 1 existing assertion changed or removed\n"
              "- a b/x:y.test.js:30 test skipped (.skip)\n"
              "- a b/x:y.test.js:41 test skipped (.skip)\n"
              "- a b/x:y.test.js:50 test skipped (.skip), in a new test\n"
              "- .eslintrc:3 lint rule disabled (eslint-disable)\n"
              "- new files: not all scanned: git's list of them passed 8 MiB\n"
              "- … and 7 more: `git diff -U0 1234` and the untracked files show every one") ==
          "- a b/x:y.test.js:30 test skipped (.skip), 2 places; 1 existing assertion changed or "
          "removed; test skipped (.skip), in a new test\n"
          "- .eslintrc:3 lint rule disabled (eslint-disable)\n"
          "- new files: not all scanned: git's list of them passed 8 MiB\n"
          "- spec/add.spec.js:1 existing test it stores removed or renamed; 4 existing assertions "
          "changed or removed\n"
          "- … and 7 more: `git diff -U0 1234` and the untracked files show every one");
    CHECK(lol::app::by_file("- a.js:1 test skipped (.skip)\n- b.js:1 test skipped (.skip)\n"
                            "- c.js:1 test skipped (.skip)\n- c.js:9 test skipped (.skip)",
                            1) == "- a.js:1 test skipped (.skip)\n- … and 2 more files");
    // A colon and a blank in a name: two files were one, `tests/api`.
    constexpr std::string_view kColons = "- tests/api: legacy.cpp:5 test skipped (SKIP)\n"
                                         "- tests/api: 9 lives.cpp:7 test skipped (SKIP)";
    CHECK(lol::app::by_file(kColons) == kColons);
    for (const std::string_view alone :
         {"", "- a.test.js:1 test skipped (.skip)", "Cannot tell what this run changed: 12: why"}) {
        CHECK(lol::app::by_file(alone) == alone);
    }
}
