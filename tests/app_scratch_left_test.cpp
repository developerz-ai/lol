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

TEST_CASE("what a run fetched and left is named, with its size and what frees it", "[app]") {
    const lol::test::TempDir dir;
    const auto began = system_clock::now();
    CHECK(scratch_left(dir.path() / "none", began, 1).empty());
    const auto server = dir.path() / "it's mysql" / "bin" / "mysqld";
    put(server, 3'000'000);
    put(dir.path() / "mysql.tar.xz", 1'000'000);
    put(dir.path() / "bash" / "s1" / "c1.log", 10'000);
    put(dir.path() / "kept" / "notes.txt", 5'000'000); // the user's own file
    // Unpacked, a file has the date it had where it was packed.
    const std::array<timeval, 2> old{{{.tv_sec = 1'000'000'000, .tv_usec = 0},
                                      {.tv_sec = 1'000'000'000, .tv_usec = 0}}};
    REQUIRE(::utimes(server.c_str(), old.data()) == 0);

    const auto left = scratch_left(dir.path(), began, 2'000'000);
    INFO(left);
    CHECK(left.starts_with("Left on disk by this run: 4 MB, in " + dir.path().string() +
                           ": it's mysql (3 MB), mysql.tar.xz (1 MB). "));
    CHECK(left.ends_with("rm -rf '" + dir.path().string() + "/it'\\''s mysql' '" +
                         dir.path().string() + "/mysql.tar.xz'"));
    // Little of it, or all of it from before this run: nothing to say.
    CHECK(scratch_left(dir.path(), began).empty());
    CHECK(scratch_left(dir.path(), system_clock::now() + std::chrono::hours(1), 1).empty());
}
