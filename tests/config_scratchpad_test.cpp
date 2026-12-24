#include "lol/config/project.hpp"
#include "lol/config/scratchpad.hpp"
#include "lol/os/places.hpp"

#include "support/mount_ids.hpp"
#include "support/process_state.hpp"
#include "support/temp_dir.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sched.h>
#include <sys/mount.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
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

TEST_CASE("scratchpad: /tmp/lol-<uid>/scratchpad/<name>-XXXXXX, 0700 whatever the umask",
          "[config]") {
    CHECK(scratchpads_root() == fs::path(lol::os::kTmp) / user_dir() / "scratchpad");

    // 0777 masks the owner's bits too: a first run must still enter what it made.
    for (const mode_t umask : {mode_t{0077}, mode_t{0777}}) {
        INFO("umask " << umask);
        const lol::test::TempDir dir;
        const auto root = scratchpads_root(dir.path());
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
    // No mount id from this kernel: nothing proves the pad is on its root's mount, so it stays.
    CHECK(fs::exists(path / "sub" / "x.py") == !lol::test::kernel_gives_mount_ids());
    CHECK(fs::exists(path) == !lol::test::kernel_gives_mount_ids());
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
    CHECK(fs::is_empty(dir / "moved") == lol::test::kernel_gives_mount_ids());
}

TEST_CASE("scratchpad: a tmp, or a directory above it, others can change means none", "[config]") {
    const lol::test::TempDir dir;
    const auto open_dir = dir / "open";
    const auto tmp = open_dir / "tmp";
    fs::create_directories(tmp);
    const auto root = scratchpads_root(tmp);
    REQUIRE(::chmod(open_dir.c_str(), 0700) == 0);
    REQUIRE(::chmod(tmp.c_str(), 0777) == 0);
    auto pad = Scratchpad::open(root, "4");
    REQUIRE_FALSE(pad);
    CHECK(fs::is_empty(tmp));                  // nothing made there
    REQUIRE(::chmod(tmp.c_str(), 01777) == 0); // like /tmp: nobody can rename our entry
    CHECK(Scratchpad::open(root, "4"));
    REQUIRE(::chmod(open_dir.c_str(), 0777) == 0); // but one above could swap the whole tmp
    CHECK_FALSE(Scratchpad::open(root, "4"));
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
    if (!lol::test::kernel_gives_mount_ids()) { // no proof of the mount: the pad stays whole
        const lol::config::Fd pad{::open((dir / "pad").c_str(), O_RDONLY | O_DIRECTORY)};
        std::array<lol::config::DirLevel, lol::config::kExitDepth> walk{};
        CHECK(lol::config::remove_dir(top.get(), "pad", pad.get(), walk) == 1);
        CHECK(fs::exists(dir / "pad" / "top.txt"));
        return;
    }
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

TEST_CASE("scratchpad: many siblings, files and dirs mixed, all go in passes from the start",
          "[config]") {
    const lol::test::TempDir dir;
    for (int i = 0; i < 300; ++i) {
        const auto at = dir / "pad" / std::format("e{}", i);
        if (i % 3 == 0) {
            fs::create_directories(at / "in");
            std::ofstream(at / "in" / "f") << "f";
        } else {
            fs::create_directories(at.parent_path());
            std::ofstream(at) << "f";
        }
    }
    const lol::config::Fd top{::open(dir.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    const lol::config::Fd pad{::open((dir / "pad").c_str(), O_RDONLY | O_DIRECTORY)};
    std::array<lol::config::DirLevel, lol::config::kExitDepth> walk{};
    // No mount id from this kernel: no proof, so the pad stays whole; else all of it goes.
    const bool ids = lol::test::kernel_gives_mount_ids();
    CHECK(lol::config::remove_dir(top.get(), "pad", pad.get(), walk) == (ids ? 0U : 1U));
    CHECK(fs::exists(dir / "pad" / "e1") == !ids);
    CHECK(fs::exists(dir / "pad") == !ids);
}

TEST_CASE("scratchpad: a directory is entered only on positive proof of the same mount",
          "[config]") {
    using lol::config::kStatxMntId;
    using lol::config::MountId;
    using lol::config::same_mount;
    CHECK(same_mount(MountId{.mask = kStatxMntId, .id = 7}, MountId{.mask = kStatxMntId, .id = 7}));
    CHECK_FALSE(same_mount(MountId{.mask = 0, .id = 7}, MountId{.mask = kStatxMntId, .id = 7}));
    CHECK_FALSE(same_mount(MountId{.mask = kStatxMntId, .id = 7}, MountId{.mask = 0, .id = 7}));
    CHECK_FALSE(
        same_mount(MountId{.mask = kStatxMntId, .id = 8}, MountId{.mask = kStatxMntId, .id = 7}));

    const lol::test::TempDir dir;
    fs::create_directory(dir / "sub");
    const lol::config::Fd here{::open(dir.path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    const lol::config::Fd sub{::open((dir / "sub").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    const auto above = lol::config::mount_id(here.get());
    if ((above.mask & kStatxMntId) == 0) {
        SKIP("statx gives no mount id before Linux 5.8: nothing is entered there");
    }
    CHECK(same_mount(lol::config::mount_id(sub.get()), above));
    const lol::config::Fd root{::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    const lol::config::Fd proc{::open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (proc && fs::is_directory("/proc/self")) { // another mount, by its id
        CHECK_FALSE(
            same_mount(lol::config::mount_id(proc.get()), lol::config::mount_id(root.get())));
    }
}

#if defined(__linux__)
namespace {

// In a forked child, in its own user and mount namespace (no root needed where the kernel allows
// it): `mine` bind-mounted inside a pad and over a second pad, then both removed. 0: the mounts'
// files are left, the pad's own went; 77: no namespace or mount here; else a failure.
int bind_mounted_pads(const fs::path& dir) {
    const uid_t uid = ::geteuid();
    if (::unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) {
        return 77;
    }
    const auto map = std::format("{} {} 1", uid, uid);
    const int fd = ::open("/proc/self/uid_map", O_WRONLY | O_CLOEXEC);
    const bool mapped =
        fd >= 0 && ::write(fd, map.data(), map.size()) == static_cast<ssize_t>(map.size());
    if (fd >= 0) {
        ::close(fd);
    }
    if (!mapped ||
        ::mount(
            (dir / "mine").c_str(), (dir / "pads/pad/sub").c_str(), nullptr, MS_BIND, nullptr) !=
            0 ||
        ::mount((dir / "mine").c_str(), (dir / "pads/pad2").c_str(), nullptr, MS_BIND, nullptr) !=
            0) {
        return 77;
    }
    const lol::config::Fd pads{::open((dir / "pads").c_str(), O_RDONLY | O_DIRECTORY)};
    const lol::config::Fd pad{::open((dir / "pads/pad").c_str(), O_RDONLY | O_DIRECTORY)};
    const lol::config::Fd pad2{::open((dir / "pads/pad2").c_str(), O_RDONLY | O_DIRECTORY)};
    std::array<lol::config::DirLevel, lol::config::kExitDepth> walk{};
    const auto inside = lol::config::remove_dir(pads.get(), "pad", pad.get(), walk);
    const auto over = lol::config::remove_dir(pads.get(), "pad2", pad2.get(), walk);
    const bool kept = ::access((dir / "mine/keep.txt").c_str(), F_OK) == 0;
    const bool own_gone = ::access((dir / "pads/pad/x.txt").c_str(), F_OK) != 0;
    return inside > 0 && over == 1 && kept && own_gone ? 0 : 1;
}

} // namespace
#endif

TEST_CASE("scratchpad: a bind mount inside a pad, or over one, keeps its files",
          "[config][linux]") {
#if !defined(__linux__)
    SKIP("macOS has no bind mount");
#else
    const lol::test::TempDir dir;
    fs::create_directories(dir / "pads/pad/sub");
    fs::create_directories(dir / "pads/pad2");
    fs::create_directories(dir / "mine");
    std::ofstream(dir / "mine/keep.txt") << "mine";
    std::ofstream(dir / "pads/pad/x.txt") << "x";
    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        ::_exit(bind_mounted_pads(dir.path()));
    }
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFEXITED(status));
    if (WEXITSTATUS(status) == 77) {
        SKIP("the kernel refuses an unprivileged user and mount namespace or a bind mount in it");
    }
    CHECK(WEXITSTATUS(status) == 0);
    CHECK(fs::exists(dir / "mine/keep.txt"));
    CHECK_FALSE(fs::exists(dir / "pads/pad/x.txt"));
#endif
}
