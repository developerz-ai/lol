#include "lol/tools/watch.hpp"

#include "support/temp_dir.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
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
