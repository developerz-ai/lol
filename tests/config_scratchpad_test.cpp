#include "lol/config/project.hpp"
#include "lol/config/scratchpad.hpp"

#include "support/process_state.hpp"
#include "support/temp_dir.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using lol::config::open_scratchpads;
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

TEST_CASE("scratchpad: a symlink where lol-<uid> goes means none, nothing made through it",
          "[config]") {
    const lol::test::TempDir dir;
    fs::create_directories(dir / "elsewhere");
    fs::create_directory_symlink(dir / "elsewhere", dir / user_dir());
    const auto root = dir / user_dir() / "scratchpad";
    auto pad = Scratchpad::open(root, "7");
    REQUIRE_FALSE(pad);
    CHECK(pad.error().message.contains("symlink"));
    CHECK(fs::is_empty(dir / "elsewhere"));
    CHECK_FALSE(open_scratchpads(root));
}

TEST_CASE("scratchpad: a file where the root goes means none too", "[config]") {
    const lol::test::TempDir dir;
    fs::create_directory(dir / user_dir());
    std::ofstream(dir / user_dir() / "scratchpad") << "x";
    CHECK_FALSE(Scratchpad::open(dir / user_dir() / "scratchpad", "3"));
}

TEST_CASE("scratchpad: a session's name holds its lol home, so two homes never share one",
          "[config]") {
    const auto mine = scratchpad_name(12, "/home/me/.lol");
    CHECK(mine == lol::config::path_hash("/home/me/.lol") + "-12");
    CHECK(mine != scratchpad_name(12, "/tmp/test-home/.lol"));
    CHECK(mine != scratchpad_name(1, "/home/me/.lol"));
}

TEST_CASE("scratchpad: $TMPDIR/lol-<uid>/scratchpad/<name>-XXXXXX, 0700 whatever the umask",
          "[config]") {
    CHECK(scratchpads_root(env_with(std::nullopt)) == fs::path("/tmp") / user_dir() / "scratchpad");
    CHECK(scratchpads_root(env_with("/var/tmp/me")) ==
          fs::path("/var/tmp/me") / user_dir() / "scratchpad");

    // 0777 masks the owner's bits too: a first run must still enter what it made.
    for (const mode_t umask : {mode_t{0077}, mode_t{0777}}) {
        INFO("umask " << umask);
        const lol::test::TempDir dir;
        const auto root = scratchpads_root(env_with(dir.path().string()));
        std::optional<lol::test::ScopedUmask> mask(std::in_place, umask);
        auto pad = Scratchpad::open(root, "42");
        mask.reset();
        REQUIRE(pad);
        CHECK(pad->path().parent_path() == root);
        CHECK(pad->path().filename().string().starts_with("42-"));
        CHECK(pad->path().filename().string().size() == 3 + 6);
        CHECK(mode_of(root.parent_path()) == 0700);
        CHECK(mode_of(root) == 0700);
        CHECK(mode_of(pad->path()) == 0700);
        CHECK(open_scratchpads(root));
    }
}

TEST_CASE("scratchpad: a lol-<uid> open to others is closed by open, refused by the sweep",
          "[config]") {
    const lol::test::TempDir dir;
    const auto root = dir / user_dir() / "scratchpad";
    REQUIRE(::mkdir((dir / user_dir()).c_str(), 0700) == 0);
    REQUIRE(::mkdir(root.c_str(), 0700) == 0);
    REQUIRE(::chmod((dir / user_dir()).c_str(), 0777) == 0);
    CHECK_FALSE(open_scratchpads(root));
    auto pad = Scratchpad::open(root, "1");
    REQUIRE(pad);
    CHECK(mode_of(dir / user_dir()) == 0700);
    CHECK(open_scratchpads(root));
}

TEST_CASE("scratchpad: every open is a new dir, so a resume never shares nor empties the old one",
          "[config]") {
    const lol::test::TempDir dir;
    const auto root = dir / user_dir() / "scratchpad";
    auto first = Scratchpad::open(root, "9");
    REQUIRE(first);
    std::ofstream(first->path() / "x.py") << "print(1)";
    {
        auto again = Scratchpad::open(root, "9");
        REQUIRE(again);
        CHECK(again->path() != first->path());
        CHECK(fs::is_empty(again->path()));
        CHECK(fs::exists(first->path() / "x.py"));
    }
    CHECK(fs::exists(first->path() / "x.py")); // the resume's going took only its own
}

TEST_CASE("scratchpad: deleted when its owner goes; a symlink inside is not followed", "[config]") {
    const lol::test::TempDir dir;
    fs::create_directories(dir / "outside");
    std::ofstream(dir / "outside" / "keep.txt") << "mine";
    fs::path path;
    {
        auto pad = Scratchpad::open(dir / user_dir() / "scratchpad", "5");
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

TEST_CASE("scratchpad: one moved away and replaced: its owner empties it, never the replacement",
          "[config]") {
    const lol::test::TempDir dir;
    fs::path path;
    {
        auto pad = Scratchpad::open(dir / user_dir() / "scratchpad", "6");
        REQUIRE(pad);
        path = pad->path();
        std::ofstream(path / "x.py") << "print(1)";
        fs::rename(path, dir / "moved");
        fs::create_directory(path);
        std::ofstream(path / "theirs.txt") << "keep";
    }
    CHECK(fs::exists(path / "theirs.txt"));
    CHECK(fs::is_empty(dir / "moved"));
}

TEST_CASE("scratchpad: a $TMPDIR others can write that is not sticky means none", "[config]") {
    const lol::test::TempDir dir;
    const auto tmp = dir / "shared";
    fs::create_directory(tmp);
    const auto root = tmp / user_dir() / "scratchpad";
    REQUIRE(::chmod(tmp.c_str(), 0777) == 0);
    auto pad = Scratchpad::open(root, "4");
    REQUIRE_FALSE(pad);
    CHECK(pad.error().message.contains("not sticky"));
    CHECK(fs::is_empty(tmp));                  // nothing made there
    REQUIRE(::chmod(tmp.c_str(), 01777) == 0); // like /tmp: nobody can rename our entry
    CHECK(Scratchpad::open(root, "4"));
}

TEST_CASE("scratchpad: emptied as deep as the walk has room, the rest counted", "[config]") {
    const lol::test::TempDir dir;
    auto deep = dir / "pad";
    for (int i = 0; i < 40; ++i) {
        deep /= "d";
    }
    fs::create_directories(deep);
    std::ofstream(deep / "x.txt") << "x";
    std::ofstream(dir / "pad" / "top.txt") << "t";
    const lol::config::Fd top{::open(dir.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    {
        const lol::config::Fd pad{::open((dir / "pad").c_str(), O_RDONLY | O_DIRECTORY)};
        std::array<lol::config::DirLevel, lol::config::kExitDepth> walk{};
        CHECK(lol::config::remove_dir(top.get(), "pad", pad.get(), walk) > 0);
        CHECK_FALSE(fs::exists(dir / "pad" / "top.txt"));
        CHECK(fs::exists(deep / "x.txt")); // deeper than 16: stays
    }
    const lol::config::Fd pad{::open((dir / "pad").c_str(), O_RDONLY | O_DIRECTORY)};
    std::vector<lol::config::DirLevel> walk(lol::config::kSweepDepth);
    CHECK(lol::config::remove_dir(top.get(), "pad", pad.get(), walk) == 0);
    CHECK_FALSE(fs::exists(dir / "pad"));
}

// A mount inside a pad needs root (or a user namespace) to make in a test: the predicate
// remove_dir asks before it descends is checked on mounts every Linux box has.
TEST_CASE("scratchpad: never descends into another mount", "[config]") {
    const lol::test::TempDir dir;
    fs::create_directory(dir / "sub");
    const lol::config::Fd here{::open(dir.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    CHECK(lol::config::same_mount(here.get(), "sub"));
    const lol::config::Fd root{::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (!fs::is_directory("/proc/self")) {
        SKIP("no /proc mounted");
    }
    CHECK_FALSE(lol::config::same_mount(root.get(), "proc")); // another device, a mount root
}
