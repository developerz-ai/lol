#include "lol/store/snapshots.hpp"

#include "support/store_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using namespace lol::store;
using lol::store::test::make_repo;
using lol::store::test::read_file;
using lol::store::test::TempDir;
using lol::store::test::write_file;

TEST_CASE("snapshots: a work tree that does not exist is an error", "[store]") {
    const TempDir dir;
    SystemRunner runner;
    auto snaps =
        Snapshots::for_repo(runner, lol::store::test::paths_of(dir), dir.path() / "missing");
    auto tree = snaps.take(1);
    REQUIRE_FALSE(tree);
}

TEST_CASE("snapshots: undo restores edits and deletions, removes created files, never touches "
          "the repo's .git",
          "[store]") {
    const TempDir dir;
    SystemRunner runner;
    const auto repo = make_repo(dir.path() / "repo");
    write_file(repo / ".gitignore", "ignored.log\n");
    write_file(repo / "src" / "a.cpp", "int a = 1;\n");
    write_file(repo / "gone.txt", "keep me\n");
    write_file(repo / "ignored.log", "noise\n");
    const std::string repo_head = lol::store::test::git(repo, {"rev-parse", "HEAD"}).out;
    const std::string repo_status = lol::store::test::git(repo, {"status", "--porcelain"}).out;

    auto snaps = Snapshots::for_repo(runner, lol::store::test::paths_of(dir), repo);
    const auto before = snaps.take(1).value();

    write_file(repo / "src" / "a.cpp", "int a = 2;\n");
    std::filesystem::remove(repo / "gone.txt");
    write_file(repo / "src" / "new.cpp", "new\n");
    write_file(repo / "ignored.log", "changed noise\n");
    const auto after = snaps.take(1).value();
    CHECK(after != before);

    auto touched = snaps.undo(before, after).value();
    std::ranges::sort(touched);
    CHECK(touched == std::vector<std::string>{"gone.txt", "src/a.cpp", "src/new.cpp"});
    CHECK(read_file(repo / "src" / "a.cpp") == "int a = 1;\n");
    CHECK(read_file(repo / "gone.txt") == "keep me\n");
    CHECK_FALSE(std::filesystem::exists(repo / "src" / "new.cpp"));
    CHECK(read_file(repo / "ignored.log") == "changed noise\n"); // ignored: not snapshotted

    CHECK(lol::store::test::git(repo, {"rev-parse", "HEAD"}).out == repo_head);
    CHECK(lol::store::test::git(repo, {"status", "--porcelain"}).out == repo_status);
    CHECK(snaps.git_dir().parent_path() == lol::store::test::paths_of(dir).snapshots());
}

TEST_CASE("snapshots: trees survive gc while their session lives, go when it is dropped",
          "[store]") {
    const TempDir dir;
    SystemRunner runner;
    const auto repo = make_repo(dir.path() / "repo");
    auto snaps = Snapshots::for_repo(runner, lol::store::test::paths_of(dir), repo);
    write_file(repo / "f", "one\n");
    const auto t1 = snaps.take(7).value();
    write_file(repo / "f", "two\n");
    const auto t2 = snaps.take(8).value();
    CHECK(snaps.sessions().value() == std::vector<std::int64_t>{7, 8});

    REQUIRE(snaps.drop_session(7));
    REQUIRE(snaps.gc());
    CHECK(snaps.sessions().value() == std::vector<std::int64_t>{8});
    auto cat = [&](const std::string& tree) {
        return lol::store::test::git(
                   repo, {"--git-dir=" + snaps.git_dir().string(), "cat-file", "-e", tree})
            .exit_code;
    };
    CHECK(cat(t2) == 0);
    CHECK(cat(t1) != 0);
}

TEST_CASE("snapshots: every tree of a live session survives gc, not only its newest", "[store]") {
    const TempDir dir;
    SystemRunner runner;
    const auto repo = make_repo(dir.path() / "repo");
    auto snaps = Snapshots::for_repo(runner, lol::store::test::paths_of(dir), repo);
    write_file(repo / "f", "one\n");
    const auto first = snaps.take(7).value();
    write_file(repo / "f", "two\n");
    const auto second = snaps.take(7).value();
    REQUIRE(first != second);

    REQUIRE(snaps.gc());
    for (const std::string& tree : {first, second}) {
        CHECK(lol::store::test::git(
                  repo, {"--git-dir=" + snaps.git_dir().string(), "cat-file", "-e", tree})
                  .exit_code == 0);
    }
    namespace fs = std::filesystem;
    CHECK(fs::status(snaps.git_dir().parent_path()).permissions() == fs::perms::owner_all);
}
