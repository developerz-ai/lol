#include "lol/agent/commands.hpp"
#include "lol/app/help.hpp"
#include "lol/ui/text.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using lol::app::command_list;
using lol::app::FileCommand;
using lol::app::help_rows;

namespace {

std::string row_of(const std::vector<std::string>& rows, std::string_view start) {
    const auto it = std::ranges::find_if(
        rows, [&](const std::string& r) { return r.starts_with(std::format("   {}", start)); });
    return it == rows.end() ? "" : *it;
}

} // namespace

TEST_CASE("help: every command of lol's own has a row that says what it does", "[app]") {
    const auto rows = help_rows({}, 100, {});
    const auto check = [&rows](std::string_view name) {
        INFO(name);
        const auto row = row_of(rows, std::format("/{} ", name));
        CHECK(row.size() > name.size() + 20);
    };
    std::ranges::for_each(lol::agent::kRunCommands, check);
    std::ranges::for_each(lol::agent::kHousekeeping, check);
    CHECK_FALSE(std::ranges::any_of(rows, [](const auto& r) { return r.contains("from files"); }));
    CHECK(row_of(rows, "/goal ") ==
          "   /goal <goal>       work until it is done: a judge checks before it ends");
    CHECK(row_of(rows, "/feature ") ==
          "   /feature <goal>    the same, straight to the build and the merged PR");
}

TEST_CASE("help: every key the REPL takes is listed", "[app]") {
    const auto rows = help_rows({}, 80, {});
    for (const auto* key : {"Esc",
                            "Ctrl-C",
                            "Ctrl-R",
                            "Ctrl-J",
                            "Ctrl-Z",
                            "Ctrl-O",
                            "Ctrl-T",
                            "Ctrl-S",
                            "@path",
                            "!command"}) {
        INFO(key);
        CHECK(std::ranges::any_of(rows, [&](const auto& row) { return row.contains(key); }));
    }
}

TEST_CASE("help: the list under the prompt has the most used first, then the files'", "[app]") {
    const std::vector<FileCommand> files{
        {.name = "ship", .takes = "<v>", .does = "Ship it. Use it on Fridays."},
        {.name = "review", .takes = "", .does = "Reads the diff.", .skill = true},
        {.name = "goal", .takes = "", .does = "A skill of that name.", .skill = true},
        {.name = "od\x1b[2Jd", .takes = "", .does = "Cannot be typed."},
        {.name = "two words", .takes = "", .does = "Nor can this."},
        {.name = "two\nlines", .takes = "", .does = "Nor this."}};
    const auto list = command_list(files);
    std::vector<std::string> names;
    for (const auto& c : list) {
        names.push_back(c.name);
    }
    CHECK(std::vector(names.begin(), names.begin() + 8) ==
          std::vector<std::string>{
              "goal", "feature", "planx", "model", "effort", "resume", "status", "help"});
    CHECK(std::vector(names.end() - 3, names.end()) ==
          std::vector<std::string>{"exit", "ship", "review"});
    CHECK(list[list.size() - 2].does == "Ship it"); // worded as in /help
    CHECK(list[list.size() - 2].takes == "<v>");
}

TEST_CASE("help: a project's command shows its first sentence, made safe", "[app]") {
    const std::vector<FileCommand> files{
        {.name = "release",
         .takes = "<version>",
         .does = "Release the shop. Use for \"release\", \"cut a tag\"."},
        {.name = "odd", .takes = "", .does = "Turns\x1b[2J it red\nand more"},
        {.name = "hinted", .takes = "<a>\n<b>", .does = "In two lines"},
        {.name = "a-command-with-a-very-long-name", .takes = "", .does = "Short."}};
    const auto rows = help_rows(files, 100, {});
    CHECK(row_of(rows, "/release <version>").ends_with("  Release the shop"));
    CHECK(row_of(rows, "/odd").ends_with("  Turns it red"));
    CHECK(row_of(rows, "/hinted <a>").ends_with("  In two lines"));
    CHECK_FALSE(std::ranges::any_of(rows, [](const auto& r) { return r.contains('\n'); }));
    CHECK(row_of(rows, "/a-command-with-a-very-long-name").ends_with("  Short."));
}

TEST_CASE("help: no row is wider than the terminal, and no name is cut", "[app]") {
    const std::vector<FileCommand> files{{.name = "release", .takes = "", .does = "Release it."}};
    for (std::size_t width = 24; width <= 160; ++width) {
        INFO(width);
        const auto rows = help_rows(files, width, {.color = true});
        for (const auto& row : rows) {
            CHECK(lol::ui::text::width(row) <= width);
        }
        CHECK(std::ranges::any_of(rows,
                                  [](const auto& r) { return r.contains("/autocompact [N%]"); }));
    }
}
