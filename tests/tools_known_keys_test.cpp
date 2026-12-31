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

TEST_CASE("a tool knows a failure by its words also where a key is a part of them", "[tools]") {
    // Failure first: they had their marks already as they were looked at. A glob failed in a
    // checkout of another user's instead of walking it.
    struct Case {
        std::string_view program;
        std::string_view phrase; // and a key
        std::string_view says;
        Tool tool;
        std::string_view then;
    };

    const std::vector<Case> cases{
        {"git",
         "dubious ownership",
         "fatal: detected dubious ownership in repository",
         glob_tool(),
         "a.txt"},
        {"git", "not a git repository", "fatal: not a git repository", glob_tool(), "a.txt"},
        {"rg",
         "regex parse error",
         "rg: regex parse error:\nerror: unclosed group",
         grep_tool(),
         "invalid regex `x`: unclosed group"},
    };
    for (const auto& [program, phrase, says, tool, then] : cases) {
        CAPTURE(phrase);
        const lol::config::Scrubber known{std::vector<std::string>{std::string(phrase)}};
        ToolHarness h;
        h.services.scrubber = [&known] { return &known; };
        (void)put(h.dir, "a.txt", "x\n");
        (void)put(h.dir, ".git/HEAD", "ref: refs/heads/main\n"); // else git is not asked at all
        const auto fails = put(h.dir,
                               std::format(".bin/{}", program),
                               std::format("#!/bin/sh\n: > '{}'\nprintf '{}\\n' >&2\nexit {}\n",
                                           (h.dir / "asked").string(),
                                           says,
                                           program == "git" ? 128 : 2));
        std::filesystem::permissions(fails, std::filesystem::perms::owner_all);
        const auto path = std::format("{}:/usr/bin:/bin", fails.parent_path().string());
        const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
        const auto r = h.call(tool, {{"pattern", tool.name == "glob" ? "*.txt" : "x"}});
        INFO(r.content);
        CHECK(std::filesystem::exists(h.dir / "asked"));
        CHECK(r.content.starts_with(then));
    }
}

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
        INFO(said); // as it is: the session's scrubber comes later, and may not know a part
        CHECK(said.contains(lol::config::kRedacted));
        CHECK_FALSE(lol::test::holds_part_of_wide(said));
    }
}
