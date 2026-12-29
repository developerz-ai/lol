#include "lol/agent/files.hpp"

#include "support/agent_fakes.hpp"
#include "support/process_state.hpp"
#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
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
