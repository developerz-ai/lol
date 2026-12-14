#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

TEST_CASE("support: a TempDir and its contents are gone after scope", "[support]") {
    fs::path kept;
    {
        const lol::test::TempDir dir;
        kept = dir.path();
        fs::create_directories(dir / "a/b");
        std::ofstream(dir / "a/b/file.txt") << "x";
        REQUIRE(fs::is_regular_file(dir / "a/b/file.txt"));
    }
    CHECK_FALSE(fs::exists(kept));
}

TEST_CASE("support: two TempDirs never share a path", "[support]") {
    const lol::test::TempDir one;
    const lol::test::TempDir two;
    CHECK(one.path() != two.path());
    CHECK(fs::is_directory(one.path()));
    CHECK(fs::is_empty(two.path()));
}
