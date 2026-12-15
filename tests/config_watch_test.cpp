#include "lol/config/watch.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace std::chrono_literals;
using lol::config::FileWatcher;

namespace {

void write(const std::filesystem::path& file, std::string_view text) {
    std::ofstream out{file, std::ios::trunc};
    out << text;
}

} // namespace

TEST_CASE("watch: a missing directory is an error", "[config][watch]") {
    auto watcher = FileWatcher::create();
    REQUIRE(watcher.has_value());
    const lol::test::TempDir dir;
    const auto added = watcher->add(dir.path() / "nope" / "config.toml");
    REQUIRE_FALSE(added.has_value());
    CHECK(added.error().code == lol::config::Code::io);
}

TEST_CASE("watch: nothing changed is a timeout with no files", "[config][watch]") {
    const lol::test::TempDir dir;
    auto watcher = FileWatcher::create();
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(dir.path() / "config.toml").has_value());
    write(dir.path() / "other.txt", "not watched");
    const auto changed = watcher->wait(0ms);
    REQUIRE(changed.has_value());
    CHECK(changed->empty());
}

TEST_CASE("watch: an edit fires within 500 ms, a burst once", "[config][watch]") {
    const lol::test::TempDir dir;
    const auto config = dir.path() / "config.toml";
    const auto mcp = dir.path() / ".mcp.json";
    write(config, "[a]\n");
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());
    REQUIRE(watcher->add(mcp).has_value());

    const auto start = std::chrono::steady_clock::now();
    write(config, "[b]\n");
    write(config, "[c]\n");
    write(mcp, "{}"); // created after the watch started
    const auto changed = watcher->wait(500ms);
    REQUIRE(changed.has_value());
    CHECK(std::chrono::steady_clock::now() - start < 500ms);
    CHECK(*changed == std::vector<std::filesystem::path>{mcp, config});

    // The burst was reported once.
    const auto again = watcher->wait(0ms);
    REQUIRE(again.has_value());
    CHECK(again->empty());
}

TEST_CASE("watch: an atomic save (temp file + rename) fires", "[config][watch]") {
    const lol::test::TempDir dir;
    const auto config = dir.path() / "config.toml";
    write(config, "[a]\n");
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    write(dir.path() / ".config.toml.tmp", "[b]\n");
    std::filesystem::rename(dir.path() / ".config.toml.tmp", config);
    const auto changed = watcher->wait(500ms);
    REQUIRE(changed.has_value());
    CHECK(*changed == std::vector<std::filesystem::path>{config});
}
