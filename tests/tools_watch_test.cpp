#include "lol/tools/watch.hpp"

#include "support/temp_dir.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <format>
#include <string_view>
#include <vector>

using lol::test::put;
using lol::test::TempDir;
using lol::tools::FileWatch;
using Paths = std::vector<std::filesystem::path>;

TEST_CASE("watch: nothing moved, nothing reported", "[tools]") {
    const TempDir dir;
    put(dir, "CLAUDE.md", "rules");
    FileWatch w({{.path = dir / "CLAUDE.md"}, {.path = dir / "AGENTS.md"}});
    CHECK(w.changed().empty()); // the baseline is taken at construction
    CHECK(w.changed().empty());
}

TEST_CASE("watch: a file created, edited and removed is each reported once", "[tools]") {
    const TempDir dir;
    const auto file = dir / ".mcp.json";
    FileWatch w({{.path = file}});
    put(dir, ".mcp.json", "{}");
    CHECK(w.changed() == Paths{file});
    CHECK(w.changed().empty());
    put(dir, ".mcp.json", R"({"mcpServers": {}})");
    CHECK(w.changed() == Paths{file});
    std::filesystem::remove(file);
    CHECK(w.changed() == Paths{file});
    CHECK(w.changed().empty());
}

TEST_CASE("watch: a rewrite of the same size is seen", "[tools]") {
    const TempDir dir;
    const auto file = put(dir, "CLAUDE.md", "aaaa");
    FileWatch w({{.path = file}});
    // Written aside and renamed over it, as editors save: a new inode, the size kept.
    put(dir, "CLAUDE.md.tmp", "bbbb");
    std::filesystem::rename(dir / "CLAUDE.md.tmp", file);
    CHECK(w.changed() == Paths{file});
}

TEST_CASE("watch: a directory covers its entries to its depth, and no deeper", "[tools]") {
    const TempDir dir;
    const auto skills = dir / ".claude/skills";
    put(dir, ".claude/skills/release/SKILL.md", "one");
    const auto agents = dir / ".claude/agents";
    std::filesystem::create_directories(agents);
    FileWatch w({{.path = skills, .depth = 2}, {.path = agents, .depth = 1}});

    put(dir, ".claude/skills/release/SKILL.md", "one, edited");
    CHECK(w.changed() == Paths{skills}); // two levels: the SKILL.md inside a skill's dir
    put(dir, ".claude/skills/deploy/SKILL.md", "new");
    CHECK(w.changed() == Paths{skills});
    put(dir, ".claude/agents/reviewer.md", "a role");
    CHECK(w.changed() == Paths{agents});
    put(dir, ".claude/agents/nested/deep.md", "below its depth");
    CHECK(w.changed() == Paths{agents}); // the new dir is an entry
    put(dir, ".claude/agents/nested/deep.md", "below its depth, edited");
    CHECK(w.changed().empty());
}

TEST_CASE("watch: a directory that appears or goes is a change", "[tools]") {
    const TempDir dir;
    const auto commands = dir / ".claude/commands";
    FileWatch w({{.path = commands, .depth = 3}});
    put(dir, ".claude/commands/ship.md", "ship it");
    CHECK(w.changed() == Paths{commands});
    std::filesystem::remove_all(commands);
    CHECK(w.changed() == Paths{commands});
}

TEST_CASE("watch: a recursive watch does not enter a link to a directory, and sees it moved",
          "[tools]") {
    const TempDir dir;
    put(dir, "big/tree/file.md", "outside");
    put(dir, "other/file.md", "elsewhere");
    const auto commands = dir / ".claude/commands";
    std::filesystem::create_directories(commands);
    std::filesystem::create_directory_symlink(dir / "big", commands / "big");
    FileWatch w({{.path = commands, .depth = 1, .recursive = true}});
    put(dir, "big/tree/file.md", "outside, edited"); // not read by discovery either
    CHECK(w.changed().empty());
    std::filesystem::remove(commands / "big");
    std::filesystem::create_directory_symlink(dir / "other", commands / "big");
    CHECK(w.changed() == Paths{commands});
}

TEST_CASE("watch: a recursive watch sees every level", "[tools]") {
    const TempDir dir;
    put(dir, "c/a/b/c/d/e/run.md", "one");
    FileWatch w({{.path = dir / "c", .depth = 1, .recursive = true}});
    put(dir, "c/a/b/c/d/e/run.md", "one, edited");
    CHECK(w.changed() == Paths{dir / "c"});
}

TEST_CASE("watch: one path counts a bounded number of entries", "[tools]") {
    const TempDir dir;
    for (std::size_t i = 0; i <= lol::tools::kWatchedEntries; ++i) {
        put(dir, std::format("many/{:05}.md", i), "x");
    }
    FileWatch w({{.path = dir / "many", .depth = 1, .recursive = true}});
    // Past the bound (sorted last): not looked at, so a look costs the same however big.
    put(dir, std::format("many/{:05}.md", lol::tools::kWatchedEntries), "edited");
    CHECK(w.changed().empty());
    put(dir, "many/00000.md", "edited");
    CHECK(w.changed() == Paths{dir / "many"});
}

TEST_CASE("watch: a path added after the stamps is reported once, then watched", "[tools]") {
    const TempDir dir;
    const auto old_file = put(dir, "CLAUDE.md", "rules");
    FileWatch w({{.path = old_file}});
    put(dir, "CLAUDE.md", "edited while the read ran");
    const auto found = put(dir, "STYLE.md", "read after the stamps");
    const std::vector<lol::tools::Watched> latest{
        {.path = found}, {.path = old_file}, {.path = found}};
    w.set(latest);
    // No baseline for the new one: whoever read it reads it again. The kept one keeps the stamp
    // taken before the read, so the edit during it is seen.
    CHECK(w.changed() == Paths{found, old_file});
    CHECK(w.changed().empty());
    put(dir, "STYLE.md", "edited");
    CHECK(w.changed() == Paths{found});
    CHECK(w.paths().size() == 2); // named twice, watched once
}

TEST_CASE("watch: a path the latest read no longer names is watched no more", "[tools]") {
    const TempDir dir;
    const auto kept = put(dir, "CLAUDE.md", "rules");
    const auto dropped = put(dir, "STYLE.md", "style");
    FileWatch w({{.path = kept}, {.path = dropped}});
    const std::vector<lol::tools::Watched> latest{{.path = kept}};
    w.set(latest);
    put(dir, "STYLE.md", "edited after it was dropped");
    CHECK(w.changed().empty());
    CHECK(w.find(dropped) == nullptr);
    CHECK(w.paths().size() == 1);
}

TEST_CASE("watch: a path kept with other settings is stamped with them", "[tools]") {
    const TempDir dir;
    put(dir, "guides/team/old.md", "x");
    FileWatch w({{.path = dir / "guides", .depth = 1}}); // guides/*.md
    const std::vector<lol::tools::Watched> deeper{{.path = dir / "guides", .depth = 2}};
    w.set(deeper);                               // guides/*/*.md
    CHECK(w.changed() == Paths{dir / "guides"}); // no baseline at the new depth: read again
    CHECK(w.changed().empty());
    put(dir, "guides/team/rules.md", "in a dir that was there"); // only depth 2 sees it
    CHECK(w.changed() == Paths{dir / "guides"});
    REQUIRE(w.paths().size() == 1);
    CHECK(w.paths().front().depth == 2);
}

TEST_CASE("watch: dirs a reader skips are left out before they count", "[tools]") {
    const TempDir dir;
    for (std::size_t i = 0; i <= lol::tools::kWatchedEntries; ++i) {
        put(dir, std::format("all/.git/objects/{:05}", i), "x");
    }
    put(dir, "all/docs/README.md", "x");
    const auto skip = [](std::string_view name) { return name == ".git"; };
    FileWatch w({{.path = dir / "all", .depth = 1, .recursive = true, .skip = +skip}});
    put(dir, "all/docs/RULES.md", "the first match"); // sorted after .git's 4,097 entries
    CHECK(w.changed() == Paths{dir / "all"});
}
