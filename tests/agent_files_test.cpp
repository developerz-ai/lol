#include "lol/agent/files.hpp"

#include "support/agent_fakes.hpp"
#include "support/process_state.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
namespace fs = std::filesystem;

std::vector<std::string> names_in(const fs::path& dir) {
    std::vector<std::string> out;
    for (const auto& e : fs::directory_iterator(dir)) {
        out.push_back(e.path().filename().string());
    }
    std::ranges::sort(out);
    return out;
}

} // namespace

TEST_CASE("write_text: a parent that is a file is an error naming it", "[agent][files]") {
    TempDir d;
    d.write("blocker", "x");
    auto r = write_text(d.path() / "blocker/out.txt", "data");
    REQUIRE_FALSE(r);
    CHECK(r.error().find("blocker") != std::string::npos);
}

TEST_CASE("write_text: a planted temp name or symlink is never written through", "[agent][files]") {
    TempDir d;
    d.write("victim.txt", "secret");
    // The names a predictable temp scheme would pick for this process.
    for (const auto* suffix : {".tmp", ".tmp.XXXXXX"}) {
        fs::create_symlink(d.path() / "victim.txt", d.path() / (std::string("out.txt") + suffix));
    }
    fs::create_symlink(d.path() / "victim.txt",
                       d.path() / std::format("out.txt.tmp{}", ::getpid()));
    REQUIRE(write_text(d.path() / "out.txt", "fresh"));
    CHECK(d.read("victim.txt") == "secret");
    CHECK(d.read("out.txt") == "fresh");
    CHECK_FALSE(fs::is_symlink(d.path() / "out.txt"));
    // Sorted: '.' sorts before any digit, so the pid name comes after ".XXXXXX".
    CHECK(names_in(d.path()) == std::vector<std::string>{"out.txt",
                                                         "out.txt.tmp",
                                                         "out.txt.tmp.XXXXXX",
                                                         std::format("out.txt.tmp{}", ::getpid()),
                                                         "victim.txt"});
}

TEST_CASE("write_text: creates parents, replaces in place, keeps the mode, leaves no temp",
          "[agent][files]") {
    TempDir d;
    auto target = d.path() / "a/b/run.sh";
    REQUIRE(write_text(target, "v1"));
    CHECK(d.read("a/b/run.sh") == "v1");
    REQUIRE(::chmod(target.c_str(), 0755) == 0);
    REQUIRE(write_text(target, "v2"));
    CHECK(d.read("a/b/run.sh") == "v2");
    struct stat st{};
    REQUIRE(::stat(target.c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0755);
    CHECK(names_in(d.path() / "a/b") == std::vector<std::string>{"run.sh"});
}

TEST_CASE("read_head: a missing file is an error; a big one is read only up to the limit",
          "[agent][files]") {
    TempDir d;
    CHECK_FALSE(read_head(d.path() / "nope.txt", 10));
    d.write("big.txt", std::string(1000, 'z'));
    auto head = read_head(d.path() / "big.txt", 10);
    REQUIRE(head);
    CHECK(head->text == std::string(10, 'z'));
    CHECK(head->size == 1000);
    auto whole = read_head(d.path() / "big.txt", 4096);
    REQUIRE(whole);
    CHECK(whole->text.size() == 1000);
}

TEST_CASE("write_text: a new file honours the umask; a replaced one keeps its mode",
          "[agent][files]") {
    TempDir d;
    // Process state, put back on every exit: a shard runs many cases in this process.
    std::optional<lol::test::ScopedUmask> mask(std::in_place, 077);
    auto fresh = write_text(d.path() / "tmp/lol/out/spill.txt", "private");
    auto kept = d.path() / "shared.txt";
    d.write("shared.txt", "v1");
    REQUIRE(::chmod(kept.c_str(), 0644) == 0);
    auto replaced = write_text(kept, "v2");
    mask.reset();
    REQUIRE(fresh);
    REQUIRE(replaced);
    struct stat st{};
    REQUIRE(::stat((d.path() / "tmp/lol/out/spill.txt").c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0600);
    REQUIRE(::stat(kept.c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0644);
}

TEST_CASE("create_private_unique: a symlinked directory on the way is refused", "[agent][files]") {
    TempDir root;
    TempDir elsewhere;
    fs::create_symlink(elsewhere.path(), root.path() / "out");
    auto r = create_private_unique(root.path(), "out", "main-c1", "data");
    REQUIRE_FALSE(r);
    CHECK(r.error().find("is a symlink or not a directory") != std::string::npos);
    CHECK(names_in(elsewhere.path()).empty());
}

TEST_CASE("create_private_unique: 0600 under any umask, a fresh name every time",
          "[agent][files]") {
    TempDir root;
    std::optional<lol::test::ScopedUmask> mask(std::in_place, 022);
    auto a = create_private_unique(root.path(), "tmp/out", "main-c1", "one");
    auto b = create_private_unique(root.path(), "tmp/out", "main-c1", "two");
    mask.reset();
    REQUIRE(a);
    REQUIRE(b);
    CHECK(a.value_or(fs::path{}).filename() == "main-c1-1.txt");
    CHECK(b.value_or(fs::path{}).filename() == "main-c1-2.txt");
    struct stat st{};
    REQUIRE(::stat(a.value_or(fs::path{}).c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
    CHECK(root.read("tmp/out/main-c1-1.txt") == "one");
    CHECK(root.read("tmp/out/main-c1-2.txt") == "two");
}

TEST_CASE("read_head_inside: missing, outside and non-regular are told apart", "[agent][files]") {
    TempDir d;
    TempDir outside;
    outside.write("secret.txt", "TOKEN");
    d.write("repo/in.txt", "hello");
    fs::create_symlink(outside.path() / "secret.txt", d.path() / "repo/out.txt");
    REQUIRE(::mkfifo((d.path() / "repo/pipe").c_str(), 0600) == 0);
    const auto root = d.path() / "repo";
    auto in = read_head_inside(root, "in.txt", 3);
    REQUIRE(in);
    CHECK(in.value_or(FileHead{}).text == "hel");
    CHECK(in.value_or(FileHead{}).size == 5);
    auto out = read_head_inside(root, "out.txt", 100);
    REQUIRE_FALSE(out);
    CHECK(out.error().kind == ContainedError::Kind::outside);
    auto up = read_head_inside(root, "../repo/../repo/in.txt", 100);
    CHECK(up.has_value()); // `..` that stays inside is fine: the real path decides
    auto missing = read_head_inside(root, "nope.txt", 100);
    REQUIRE_FALSE(missing);
    CHECK(missing.error().kind == ContainedError::Kind::missing);
    auto pipe = read_head_inside(root, "pipe", 100); // returns at once, never blocks
    REQUIRE_FALSE(pipe);
    CHECK(pipe.error().kind == ContainedError::Kind::missing);
}

TEST_CASE("write_text: a replaced private file stays private under a loose umask",
          "[agent][files]") {
    TempDir d;
    auto kept = d.path() / "secret.txt";
    d.write("secret.txt", "v1");
    REQUIRE(::chmod(kept.c_str(), 0600) == 0);
    std::optional<lol::test::ScopedUmask> mask(std::in_place, 022);
    auto replaced = write_text(kept, "v2");
    mask.reset();
    REQUIRE(replaced);
    struct stat st{};
    REQUIRE(::stat(kept.c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0600);
    CHECK(names_in(d.path()) == std::vector<std::string>{"secret.txt"});
}

TEST_CASE("entry_fingerprint: a pipe is told by its type, never read; links are not followed",
          "[agent][files]") {
    TempDir dir;
    const auto fifo = dir.path() / "pipe";
    REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
    CHECK(entry_fingerprint(fifo) != 0); // returns at once: no writer is ever needed
    CHECK(entry_fingerprint(dir.path() / "gone") == 0);
    std::filesystem::create_symlink("missing", dir.path() / "dangling");
    std::filesystem::create_symlink("other", dir.path() / "dangling2");
    CHECK(entry_fingerprint(dir.path() / "dangling") != 0);
    CHECK(entry_fingerprint(dir.path() / "dangling") !=
          entry_fingerprint(dir.path() / "dangling2"));
    dir.write("f.txt", "one");
    const auto one = entry_fingerprint(dir.path() / "f.txt");
    dir.write("f.txt", "two");
    CHECK(entry_fingerprint(dir.path() / "f.txt") != one);
}
