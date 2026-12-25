#include "lol/app/scratch_left.hpp"
#include "lol/os/file.hpp"

#include "support/temp_dir.hpp"
#include "support/tools_fakes.hpp"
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

TEST_CASE("what a run fetched and left is named, with its size and what frees it", "[app]") {
    const lol::test::TempDir dir;
    const auto began = system_clock::now() - std::chrono::seconds(1);
    CHECK(scratch_left(dir.path() / "none", began, 1).empty());
    const auto server = dir.path() / "it's mysql" / "bin" / "mysqld";
    put(server, 3'000'000);
    put(dir.path() / "mysql.tar.xz", 1'000'000);
    put(dir.path() / "bash" / "s1" / "c1.log", 10'000);
    put(dir.path() / "kept" / "notes.txt", 5'000'000); // the user's own file
    // Unpacked, a file has the date it had where it was packed.
    const std::array<timeval, 2> old{
        {{.tv_sec = 1'000'000'000, .tv_usec = 0}, {.tv_sec = 1'000'000'000, .tv_usec = 0}}};
    REQUIRE(::utimes(server.c_str(), old.data()) == 0);

    const auto left = scratch_left(dir.path(), began, 2'000'000);
    INFO(left);
    CHECK(left.starts_with("Left on disk by this run: 4 MB, in " + dir.path().string() +
                           ": it's mysql (3 MB"));
    const auto born = lol::os::born(server);
    if (born &&
        born->tv_sec == old[1].tv_sec) { // macOS: made when its date says, so not surely ours
        CHECK(left.contains(
            ": it's mysql (3 MB, with files of an older date), mysql.tar.xz (1 MB). "));
        CHECK(left.ends_with("rm -rf '" + dir.path().string() + "/mysql.tar.xz'"));
    } else if (born) { // else nobody can say that the run made it
        CHECK(left.contains(": it's mysql (3 MB), mysql.tar.xz (1 MB). "));
        CHECK(left.ends_with("rm -rf '" + dir.path().string() + "/it'\\''s mysql' '" +
                             dir.path().string() + "/mysql.tar.xz'"));
    }
    // Little of it, or all of it from before this run: nothing to say.
    CHECK(scratch_left(dir.path(), began).empty());
    CHECK(scratch_left(dir.path(), system_clock::now() + std::chrono::hours(1), 1).empty());
}

TEST_CASE("nothing the user had before a run is in the command that frees its space", "[app]") {
    const lol::test::TempDir dir;
    const lol::test::TempDir elsewhere;
    const auto scratch = dir.path() / "lol";
    put(scratch / "mine" / "notes.txt", 100);        // in the scratch, from before
    put(elsewhere.path() / "photos" / "1.jpg", 100); // a directory of the user's
    put(elsewhere.path() / "pip" / "wheel", 3'000'000);
    // The run begins once a new file is younger than those: a file system's clock ticks.
    const auto began = system_clock::now();
    const auto probe = elsewhere.path() / "probe";
    const bool ticked = lol::test::poll_until([&] {
        std::filesystem::remove(probe);
        put(probe, 1);
        const auto born = lol::os::born(probe);
        return !born ||
               std::chrono::seconds(born->tv_sec) + std::chrono::nanoseconds(born->tv_nsec) >
                   began.time_since_epoch();
    });
    REQUIRE(ticked);
    put(scratch / "mine" / "fetched.bin", 3'000'000);
    put(scratch / "moved" / "fetched.bin", 3'000'000);
    std::filesystem::rename(elsewhere.path() / "photos", scratch / "moved" / "photos");
    put(scratch / "own" / "fetched.bin", 3'000'000);
    std::filesystem::create_directory_symlink(elsewhere.path() / "pip", scratch / "own" / "pip");

    const auto left = scratch_left(scratch, began, 1'000'000);
    INFO(left);
    CHECK(left.contains("Left on disk by this run: 9 MB, ")); // not what the link points to
    CHECK(left.contains("mine (3 MB, with files of an older date)"));
    CHECK(left.contains("moved (3 MB, with files of an older date)"));
    const auto frees = left.find("rm -rf");
    if (lol::os::born(probe)) {
        REQUIRE(frees != std::string::npos);
        CHECK(left.substr(frees) == "rm -rf '" + (scratch / "own").string() + "'");
    } else {
        CHECK(frees == std::string::npos);
    }
}
