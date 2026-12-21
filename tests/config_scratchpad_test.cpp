#include "lol/config/scratchpad.hpp"

#include "support/process_state.hpp"
#include "support/temp_dir.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

namespace fs = std::filesystem;
using lol::config::own_private_dir;
using lol::config::Scratchpad;
using lol::config::scratchpad_name;
using lol::config::scratchpads_root;

namespace {

mode_t mode_of(const fs::path& p) {
    struct stat st{};
    REQUIRE(::lstat(p.c_str(), &st) == 0);
    return st.st_mode & 07777;
}

lol::config::EnvLookup env_with(const std::optional<std::string>& tmpdir) {
    return [tmpdir](std::string_view name) -> std::optional<std::string> {
        return name == "TMPDIR" ? tmpdir : std::nullopt;
    };
}

std::string user_dir() {
    return std::format("lol-{}", ::geteuid());
}

} // namespace

TEST_CASE("scratchpad: a symlink where lol-<uid> goes is refused, and the fallback is used",
          "[config]") {
    const lol::test::TempDir dir;
    fs::create_directories(dir / "elsewhere");
    fs::create_directory_symlink(dir / "elsewhere", dir / user_dir());
    const auto root = dir / user_dir() / "scratchpad";
    auto pad = Scratchpad::open(root, dir / "repo/tmp/lol", "7");
    REQUIRE(pad);
    CHECK(pad->path() == dir / "repo/tmp/lol/scratchpad/7");
    CHECK(pad->refused().contains("symlink"));
    CHECK(fs::is_directory(pad->path()));
    CHECK(mode_of(pad->path()) == 0700);
    CHECK(fs::is_empty(dir / "elsewhere")); // nothing went through the link
}

TEST_CASE("scratchpad: a file where the root goes is refused too", "[config]") {
    const lol::test::TempDir dir;
    fs::create_directory(dir / user_dir());
    std::ofstream(dir / user_dir() / "scratchpad") << "x";
    auto pad = Scratchpad::open(dir / user_dir() / "scratchpad", dir / "scratch", "3");
    REQUIRE(pad);
    CHECK(pad->path() == dir / "scratch/scratchpad/3");
    CHECK_FALSE(pad->refused().empty());
}

TEST_CASE("scratchpad: a session's name holds its lol home, so two homes never share one",
          "[config]") {
    const auto mine = scratchpad_name(12, "/home/me/.lol");
    CHECK(mine.starts_with("12-"));
    CHECK(mine.size() == 3 + 16);
    CHECK(mine == scratchpad_name(12, "/home/me/.lol"));
    CHECK(mine != scratchpad_name(12, "/tmp/test-home/.lol"));
    CHECK(mine != scratchpad_name(1, "/home/me/.lol"));
}

TEST_CASE("scratchpad: $TMPDIR/lol-<uid>/scratchpad/<session>, 0700 at both levels", "[config]") {
    CHECK(scratchpads_root(env_with(std::nullopt)) == fs::path("/tmp") / user_dir() / "scratchpad");
    CHECK(scratchpads_root(env_with("/var/tmp/me")) ==
          fs::path("/var/tmp/me") / user_dir() / "scratchpad");

    const lol::test::TempDir dir;
    const auto root = scratchpads_root(env_with(dir.path().string()));
    std::optional<lol::test::ScopedUmask> mask(std::in_place, 0077);
    auto pad = Scratchpad::open(root, dir / "fallback", "42");
    mask.reset();
    REQUIRE(pad);
    CHECK(pad->refused().empty());
    CHECK(pad->path() == root / "42");
    CHECK(mode_of(root.parent_path()) == 0700);
    CHECK(mode_of(root) == 0700);
    CHECK(mode_of(pad->path()) == 0700);
    CHECK(own_private_dir(root.parent_path()));
    CHECK_FALSE(fs::exists(dir / "fallback"));
}

TEST_CASE("scratchpad: a lol-<uid> open to others is closed, not refused", "[config]") {
    const lol::test::TempDir dir;
    REQUIRE(::mkdir((dir / user_dir()).c_str(), 0700) == 0);
    REQUIRE(::chmod((dir / user_dir()).c_str(), 0777) == 0);
    CHECK_FALSE(own_private_dir(dir / user_dir()));
    auto pad = Scratchpad::open(dir / user_dir() / "scratchpad", dir / "fallback", "1");
    REQUIRE(pad);
    CHECK(pad->refused().empty());
    CHECK(mode_of(dir / user_dir()) == 0700);
}

TEST_CASE("scratchpad: the same session opened again gets the same, empty dir", "[config]") {
    const lol::test::TempDir dir;
    const auto root = dir / user_dir() / "scratchpad";
    fs::path first;
    {
        auto pad = Scratchpad::open(root, dir / "fallback", "9");
        REQUIRE(pad);
        first = pad->path();
        std::ofstream(first / "x.py") << "print(1)";
    }
    // A crash leaves one behind: the resume starts it over.
    fs::create_directories(root / "9");
    std::ofstream(root / "9" / "left.txt") << "old";
    auto again = Scratchpad::open(root, dir / "fallback", "9");
    REQUIRE(again);
    CHECK(again->path() == first);
    CHECK(fs::is_empty(again->path()));
}

TEST_CASE("scratchpad: deleted when its owner goes; a symlink inside is not followed", "[config]") {
    const lol::test::TempDir dir;
    fs::create_directories(dir / "outside");
    std::ofstream(dir / "outside" / "keep.txt") << "mine";
    fs::path path;
    {
        auto pad = Scratchpad::open(dir / user_dir() / "scratchpad", dir / "fallback", "5");
        REQUIRE(pad);
        path = pad->path();
        fs::create_directories(path / "sub");
        std::ofstream(path / "sub" / "x.py") << "print(1)";
        fs::create_directory_symlink(dir / "outside", path / "link");
        fs::create_symlink(dir / "outside" / "keep.txt", path / "sub" / "file-link");
        const Scratchpad moved(std::move(*pad)); // the moved-from one deletes nothing
        CHECK(fs::exists(path));
    }
    CHECK_FALSE(fs::exists(path));
    CHECK(fs::exists(dir / "outside" / "keep.txt"));
    CHECK(fs::is_directory(dir / user_dir() / "scratchpad")); // only the session's own dir goes
}
