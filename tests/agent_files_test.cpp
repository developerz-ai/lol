#include "lol/agent/files.hpp"

#include "support/agent_fakes.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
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
    const auto old_mask = ::umask(077); // tests run one per process: nothing else races it
    auto fresh = write_text(d.path() / "tmp/lol/out/spill.txt", "private");
    auto kept = d.path() / "shared.txt";
    d.write("shared.txt", "v1");
    REQUIRE(::chmod(kept.c_str(), 0644) == 0);
    auto replaced = write_text(kept, "v2");
    static_cast<void>(::umask(old_mask));
    REQUIRE(fresh);
    REQUIRE(replaced);
    struct stat st{};
    REQUIRE(::stat((d.path() / "tmp/lol/out/spill.txt").c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0600);
    REQUIRE(::stat(kept.c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0644);
}
