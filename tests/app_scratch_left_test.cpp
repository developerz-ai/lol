#include "lol/app/scratch_left.hpp"

#include "support/temp_dir.hpp"
#include <sys/time.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

using lol::app::scratch_left;
using std::chrono::system_clock;

namespace {

void put(const std::filesystem::path& path, std::size_t bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << std::string(bytes, 'x');
    REQUIRE(out.flush());
}

} // namespace

TEST_CASE("what a run fetched and left is named, with its size", "[app]") {
    const lol::test::TempDir dir;
    const lol::test::TempDir elsewhere;
    const auto began = system_clock::now() - std::chrono::seconds(1);
    CHECK(scratch_left(dir.path() / "none", began, 1).empty());
    const auto server = dir.path() / "mysql" / "bin" / "mysqld";
    put(server, 3'000'000);
    put(dir.path() / "mysql.tar.xz", 1'000'000);
    put(dir.path() / "bash" / "s1" / "c1.log", 10'000);
    put(dir.path() / "kept" / "notes.txt", 5'000'000); // the user's own file
    put(elsewhere.path() / "cache" / "wheel", 5'000'000);
    std::filesystem::create_directory_symlink(elsewhere.path() / "cache", dir.path() / "link");
    // Unpacked, a file has the date it had where it was packed.
    const std::array<timeval, 2> old{
        {{.tv_sec = 1'000'000'000, .tv_usec = 0}, {.tv_sec = 1'000'000'000, .tv_usec = 0}}};
    REQUIRE(::utimes(server.c_str(), old.data()) == 0);

    // Told, and no more: a command to delete it named notes another program had put there.
    CHECK(scratch_left(dir.path(), began, 2'000'000) ==
          "New on disk since this run began: 4 MB, in " + dir.path().string() +
              ": mysql (3 MB), mysql.tar.xz (1 MB). lol deletes files there once they are a week "
              "old.");
    // Little of it, or all of it from before this run: nothing to say.
    CHECK(scratch_left(dir.path(), began).empty());
    CHECK(scratch_left(dir.path(), system_clock::now() + std::chrono::hours(1), 1).empty());
}

TEST_CASE("the look at what a run left ends when its time is up, wherever it is", "[app]") {
    const lol::test::TempDir dir;
    const auto began = system_clock::now() - std::chrono::seconds(1);
    SECTION("among many files") {
        for (const auto* const name : {"a", "b", "c"}) {
            put(dir.path() / name, 1'000'000);
        }
    }
    SECTION("among many directories") {
        for (const auto* const name : {"a/x", "a/y", "b/x", "b/y"}) {
            put(dir.path() / name, 1'000'000);
        }
    }
    const auto told = scratch_left(dir.path(), began, 0, std::chrono::seconds(0));
    CAPTURE(told);
    CHECK(told.starts_with("New on disk since this run began: at least "));
    CHECK((told.contains("at least 1 MB") || told.contains("at least 0 MB")));
}
