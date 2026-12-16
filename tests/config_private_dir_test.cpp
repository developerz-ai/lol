#include "lol/config/private_dir.hpp"

#include "support/temp_dir.hpp"
#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <system_error>

namespace fs = std::filesystem;
using lol::config::close_to_others;
using lol::config::create_private_dir;

namespace {

mode_t mode_of(const fs::path& p) {
    struct stat st{};
    REQUIRE(::stat(p.c_str(), &st) == 0);
    return st.st_mode & 0777;
}

} // namespace

TEST_CASE("create_private_dir names why it cannot", "[config]") {
    const lol::test::TempDir dir;
    std::ofstream(dir / "file") << "x";
    CHECK(create_private_dir(dir / "file") == std::errc::file_exists);
    CHECK(create_private_dir(dir / "file" / "below") == std::errc::file_exists);
    fs::create_symlink(dir / "gone", dir / "dangling");
    CHECK(create_private_dir(dir / "dangling"));
}

TEST_CASE("create_private_dir makes every missing directory 0700 and leaves the others",
          "[config]") {
    const lol::test::TempDir dir;
    REQUIRE(::mkdir((dir / "home").c_str(), 0700) == 0);
    REQUIRE(::chmod((dir / "home").c_str(), 0755) == 0);
    REQUIRE_FALSE(create_private_dir(dir / "home/.lol/logs"));
    REQUIRE_FALSE(create_private_dir(dir / "home/.lol/logs")); // there already: fine
    CHECK(mode_of(dir / "home") == 0755);
    CHECK(mode_of(dir / "home/.lol") == 0700);
    CHECK(mode_of(dir / "home/.lol/logs") == 0700);
}

TEST_CASE("close_to_others says when it cannot", "[config]") {
    CHECK(close_to_others("/proc/self/task") == std::errc::operation_not_permitted);
}

TEST_CASE("close_to_others closes an open directory, through a symlink too", "[config]") {
    const lol::test::TempDir dir;
    CHECK_FALSE(close_to_others(dir / "missing"));
    CHECK_FALSE(fs::exists(dir / "missing"));
    fs::create_directory(dir / "real");
    REQUIRE(::chmod((dir / "real").c_str(), 0775) == 0);
    fs::create_directory_symlink(dir / "real", dir / "link");
    CHECK_FALSE(close_to_others(dir / "link"));
    CHECK(mode_of(dir / "real") == 0700);
    CHECK(fs::is_symlink(dir / "link"));
}
