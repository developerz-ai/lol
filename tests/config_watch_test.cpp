#include "lol/config/watch.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>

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

TEST_CASE("watch: writes during the debounce are folded into one report",
          "[config][watch][concurrency]") {
    const lol::test::TempDir dir;
    const auto config = dir.path() / "config.toml";
    write(config, "[a]\n");
    auto watcher = FileWatcher::create(100ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    // Keeps writing while wait() runs, each write well inside the debounce period.
    std::jthread writer{[&] {
        for (int i = 0; i < 5; ++i) {
            write(config, std::format("[w{}]\n", i));
            std::this_thread::sleep_for(20ms);
        }
    }};
    const auto changed = watcher->wait(1000ms);
    writer.join();
    REQUIRE(changed.has_value());
    CHECK(*changed == std::vector<std::filesystem::path>{config});
    const auto again = watcher->wait(0ms);
    REQUIRE(again.has_value());
    CHECK(again->empty());
}

TEST_CASE("watch: a symlinked file fires when its target is edited", "[config][watch]") {
    const lol::test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "dotfiles");
    std::filesystem::create_directories(dir.path() / "home");
    const auto target = dir.path() / "dotfiles" / "config.toml";
    const auto link = dir.path() / "home" / "config.toml";
    write(target, "[a]\n");
    std::filesystem::create_symlink(target, link);
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(link).has_value());

    write(target, "[b]\n");
    const auto changed = watcher->wait(500ms);
    REQUIRE(changed.has_value());
    CHECK(*changed == std::vector<std::filesystem::path>{link});
}

TEST_CASE("watch: a directory moved away and recreated is watched again", "[config][watch]") {
    const lol::test::TempDir dir;
    const auto lol_dir = dir.path() / "lol";
    std::filesystem::create_directories(lol_dir);
    const auto config = lol_dir / "config.toml";
    write(config, "[a]\n");
    auto watcher = FileWatcher::create(20ms);
    REQUIRE(watcher.has_value());
    REQUIRE(watcher->add(config).has_value());

    std::filesystem::rename(lol_dir, dir.path() / "old");
    const auto moved = watcher->wait(500ms);
    REQUIRE(moved.has_value());
    CHECK(*moved == std::vector<std::filesystem::path>{config});

    std::filesystem::create_directories(lol_dir);
    write(config, "[b]\n");
    const auto rearmed = watcher->wait(500ms); // re-arms, reports the file
    REQUIRE(rearmed.has_value());
    CHECK(*rearmed == std::vector<std::filesystem::path>{config});

    write(config, "[c]\n");
    const auto edited = watcher->wait(500ms);
    REQUIRE(edited.has_value());
    CHECK(*edited == std::vector<std::filesystem::path>{config});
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
