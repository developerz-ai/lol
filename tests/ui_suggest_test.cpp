// Which rows the list under the prompt has, for what is typed and for how large a window.
#include "lol/ui/suggest.hpp"
#include "lol/ui/text.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::ui;
using V = std::vector<std::string>;

namespace {

const std::vector<Command> kCommands{
    {.name = "goal", .takes = "<goal>", .does = "work until it is done"},
    {.name = "model", .takes = "[name]", .does = "pick the model"},
    {.name = "effort",
     .takes = "[level]",
     .does = "how much it thinks",
     .words = {{.word = "auto", .means = "the default"},
               {.word = "off", .means = "no thinking"},
               {.word = "low", .means = "a little", .now = true},
               {.word = "high", .means = "the most"}}},
    {.name = "compact", .takes = "", .does = "shorten the conversation now"},
    {.name = "autocompact",
     .takes = "[N%]",
     .does = "when it does that by itself",
     .words = {{.word = "auto", .means = "when full"},
               {.word = "50%", .means = "at half", .now = true},
               {.word = "off", .means = "never"}}},
    {.name = "compact-notes", .takes = "", .does = "Shortens the notes"},
};

V rows(std::string_view input, std::size_t width = 60, std::size_t room = 20) {
    return CommandList{input, kCommands}.render(width, room, Style{});
}

V many(std::size_t room, int down = 0) {
    std::vector<Command> commands;
    for (int i = 10; i < 22; ++i) {
        commands.push_back({.name = std::format("c{}", i)});
    }
    CommandList list{"/", commands};
    for (; down > 0; --down) {
        list.down();
    }
    return list.render(60, room, Style{});
}

} // namespace

TEST_CASE("ui suggest: only a command being typed has a list", "[ui]") {
    for (const std::string_view input : {"",
                                         "goal",
                                         " /goal",
                                         "fix /goal",
                                         "/nosuch",
                                         "/usr/bin",
                                         "/goal ",
                                         "/goal fix it",
                                         "/nosuch a",
                                         "/effort most",
                                         "/effort high ",
                                         "/go\nal"}) {
        INFO(input);
        CHECK(CommandList(input, kCommands).empty());
        CHECK(rows(input).empty());
    }
}

TEST_CASE("ui suggest: names that start with what is typed, then those that contain it", "[ui]") {
    CHECK(rows("/co") == V{" ▸ /compact           shorten the conversation now",
                           "   /compact-notes     Shortens the notes",
                           "   /autocompact [N%]  when it does that by itself"});
    CHECK(rows("/mo") == V{" ▸ /model [name]      pick the model"});
    CHECK(rows("/").size() == kCommands.size()); // in the order given
    CHECK(rows("/").front() == " ▸ /goal <goal>       work until it is done");
    // Typed in full it is the first, whatever comes before it.
    const std::vector<Command> commands{{.name = "ship-it"}, {.name = "ship"}};
    CHECK(CommandList("/ship", commands).line() == "/ship");
}

TEST_CASE("ui suggest: the words a command knows, the one that holds now marked first", "[ui]") {
    CHECK(rows("/effort ") == V{"     auto  the default",
                                "     off   no thinking",
                                " ▸ ✓ low   a little",
                                "     high  the most"});
    CHECK(rows("/effort o") ==
          V{" ▸   off   no thinking", "     auto  the default", "   ✓ low   a little"});
    CHECK(CommandList("/effort hi", kCommands).line() == "/effort high");
    CHECK(CommandList("/effort hi", kCommands).completed() == "/effort high");
    // A number typed is that number, not the start of another.
    CHECK(rows("/autocompact ").size() == 3);
    CHECK(CommandList("/autocompact 5", kCommands).empty());
    CHECK(CommandList("/autocompact 50", kCommands).empty());
    CHECK(CommandList("/autocompact 50%", kCommands).line() == "/autocompact 50%");
}

TEST_CASE("ui suggest: the mark stays inside the list, and says what the line becomes", "[ui]") {
    CommandList list{"/co", kCommands};
    list.up();
    CHECK(list.line() == "/compact");
    CHECK(list.completed() == "/compact ");
    CHECK_FALSE(list.needs_more());
    for (int i = 0; i < 5; ++i) {
        list.down();
    }
    CHECK(list.line() == "/autocompact");
    CHECK_FALSE(list.needs_more()); // it may have a percentage
    CHECK(CommandList("/g", kCommands).needs_more());
}

TEST_CASE("ui suggest: eight rows, fewer in a low window, and how many are cut", "[ui]") {
    CHECK(many(20) == V{" ▸ /c10",
                        "   /c11",
                        "   /c12",
                        "   /c13",
                        "   /c14",
                        "   /c15",
                        "   /c16",
                        "   /c17",
                        "   ↓ 4 more"});
    CHECK(many(4) == V{" ▸ /c10", "   /c11", "   /c12", "   ↓ 9 more"});
    CHECK(many(4, 4) == V{"   /c12", "   /c13", " ▸ /c14", "   ↓ 7 more"}); // the marked one shows
    CHECK(many(4, 11) == V{"   /c18", "   /c19", "   /c20", " ▸ /c21"});
    CHECK(many(1, 3) == V{" ▸ /c13"});
    CHECK(many(0).empty());
}

TEST_CASE("ui suggest: a narrow window loses descriptions, never a name", "[ui]") {
    for (std::size_t width = 20; width <= 100; ++width) {
        INFO(width);
        const auto shown = CommandList{"/", kCommands}.render(width, 20, Style{.color = true});
        REQUIRE(shown.size() == kCommands.size());
        for (std::size_t i = 0; i < shown.size(); ++i) {
            CHECK(text::width(shown[i]) <= width);
            CHECK(shown[i].contains("/" + kCommands[i].name));
        }
        CHECK(shown.front().contains("work") == (width >= 30));
    }
    CHECK(rows("/mo", 32) == V{" ▸ /model [name]      pick the…"});
}

TEST_CASE("ui suggest: what a file says cannot drive the terminal", "[ui]") {
    const std::vector<Command> commands{{.name = "odd", .does = "Turns\x1b[2J it red"}};
    CHECK(CommandList("/", commands).render(60, 9, Style{}) ==
          V{" ▸ /odd               Turns it red"});
    // Nor take a second row: of each only the first line.
    const std::vector<Command> lines{
        {.name = "odd", .takes = "<a>\n<b>", .does = "One\ntwo", .words = {{.word = "x\ny"}}}};
    CHECK(CommandList("/", lines).render(60, 9, Style{}) == V{" ▸ /odd <a>           One"});
    CHECK(CommandList("/odd ", lines).render(60, 9, Style{}) == V{" ▸   x"});
}
