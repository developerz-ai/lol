#include "lol/app/help.hpp"

#include "lol/ui/text.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <string_view>

namespace lol::app {

namespace {

struct Entry {
    std::string_view name;
    std::string_view takes;
    std::string_view does;
};

constexpr std::array kWork{
    Entry{"feature", "<goal>", "build it to done: a judge checks before it ends"},
    Entry{"planx", "<goal>", "plan only, written to docs/plans/"},
    Entry{"goal", "<goal>", "the same as plain text; drops a paused task"},
    Entry{"init", "[idea]", "write this repo's CLAUDE.md, or start a repo from an idea"},
};
constexpr std::array kModel{
    Entry{"model", "[name]", "pick the model; alone: the list, by subscription and API"},
    Entry{"effort", "[level]", "how much it thinks: auto, off, low, medium or high"},
    Entry{"usage", "", "tokens, cost, and what is left of your accounts"},
};
constexpr std::array kSession{
    Entry{"status", "", "how far the run is"},
    Entry{"resume", "[n]", "go on with an earlier session"},
    Entry{"clear", "", "start a new session"},
    Entry{"compact", "", "shorten the conversation now"},
    Entry{"autocompact", "[N%]", "when it does that by itself: a percentage, auto or off"},
    Entry{"mcp", "", "the MCP servers"},
    Entry{"bug", "[text]", "write a bug report; nothing is sent"},
    Entry{"exit", "", "leave; lol -c goes on later"},
};
constexpr std::array kKeys{
    Entry{"Esc", "", "pause; your next line goes on"},
    Entry{"Ctrl-C twice", "", "leave"},
    Entry{"Up, Ctrl-R", "", "what you typed before, or search it"},
    Entry{"Ctrl-O, Ctrl-T", "", "the last tool calls, or all agents"},
    Entry{"@path", "", "attach a file; @agent text: write to one helper"},
    Entry{"!command", "", "run a command yourself; the agent sees its output"},
};

// Of a skill that says when to use it, what it does: its first sentence.
std::string_view first_sentence(std::string_view text) {
    text = text.substr(0, text.find('\n'));
    const auto end = text.find(". ");
    return end == std::string_view::npos ? text : text.substr(0, end);
}

} // namespace

std::vector<std::string>
help_rows(std::span<const FileCommand> files, std::size_t width, const ui::Style& style) {
    constexpr std::size_t kUsageCols = 22; // `  /autocompact [N%]` and a gap
    std::vector<std::string> out;
    const auto head = [&](std::string_view text) {
        out.push_back(" " + style.paint(ui::Tone::bold, ui::text::truncate(text, width - 1)));
    };
    const auto row = [&](std::string_view usage, std::string_view does) {
        const auto left = "   " + ui::text::sanitize(usage);
        const auto used = std::max(ui::text::width(left) + 2, kUsageCols);
        const auto clean = ui::text::sanitize(does);
        if (used + 8 > width) { // no room beside it: the name is what one has to type
            out.push_back(left);
            return;
        }
        out.push_back(ui::text::fit(left, used) +
                      style.paint(ui::Tone::dim, ui::text::truncate(clean, width - used)));
    };
    const auto own = [&](std::string_view title, std::span<const Entry> entries) {
        head(title);
        for (const auto& e : entries) {
            row(std::format("/{}{}{}", e.name, e.takes.empty() ? "" : " ", e.takes), e.does);
        }
    };
    head("Say what you want done, in your own words. The commands are for more control:");
    own("work", kWork);
    own("model", kModel);
    own("session", kSession);
    if (!files.empty()) {
        head("from files (.claude/ and lol's skills)");
        for (const auto& f : files) {
            row(std::format("/{}{}{}", f.name, f.takes.empty() ? "" : " ", f.takes),
                first_sentence(f.does));
        }
    }
    head("keys");
    for (const auto& e : kKeys) {
        row(e.name, e.does);
    }
    return out;
}

} // namespace lol::app
