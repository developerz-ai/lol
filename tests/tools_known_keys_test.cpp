// What a program that a tool runs says is in the tool's answer without a configured key: also one
// that goes over several lines, of which an error quotes a single one.
#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"

#include "support/fake_key.hpp"
#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"

#include <boost/json/object.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::tools;
using lol::test::put;
using lol::test::ToolHarness;

TEST_CASE("what a tool tells of a program that failed has no line of a key", "[tools]") {
    // Failure first: a line of what it said was picked before a key was looked for.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};

    struct Case {
        std::string_view program;
        Tool tool;
        boost::json::object args;
    };

    const std::vector<Case> cases{
        {"git", glob_tool(), {{"pattern", "**/*.txt"}}},
        {"git", grep_tool(), {{"pattern", "x"}}},
        {"git", read_tool(), {{"diff", "HEAD~1"}}},
        {"git", read_tool(), {{"diff", "HEAD~1"}, {"path", "a.txt"}}},
        {"git", bash_tool(), {{"command", "git reset --hard"}}},
        {"git", bash_tool(), {{"command", "git commit -m ready"}}},
        {"rg", grep_tool(), {{"pattern", "x"}}},
        {"pdftotext", read_tool(), {{"path", "a.pdf"}}},
    };
    for (const auto& [program, tool, args] : cases) {
        CAPTURE(program, tool.name, args);
        ToolHarness h;
        h.services.scrubber = [&known] { return &known; };
        if (program == "git") {
            h.repo_root = h.dir.path();
            (void)put(h.dir, ".git/HEAD", "ref: refs/heads/main\n");
        }
        (void)put(h.dir, "a.txt", "x\n");
        (void)put(h.dir, "a.pdf", "%PDF-1.4\n");
        const auto fails =
            put(h.dir,
                std::format("bin/{}", program),
                std::format("#!/bin/sh\nprintf '{}\\nfatal: no luck\\n' >&2\nexit 2\n",
                            lol::test::kWideKey));
        std::filesystem::permissions(fails, std::filesystem::perms::owner_all);
        const auto path = std::format("{}:/usr/bin:/bin", fails.parent_path().string());
        const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
        auto said = h.call(tool, args).content;
        for (const auto& note : h.agent.reminders->drain()) {
            said += "\n" + note;
        }
        // As the session shows it: a key that is whole, as in the output of a command, is taken
        // out.
        const auto shown = lol::config::scrubbed(said, &known);
        INFO(shown);
        CHECK(shown.contains(lol::config::kRedacted));
        CHECK_FALSE(lol::test::holds_part_of_wide(shown));
    }
}
