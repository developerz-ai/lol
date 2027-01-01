#include "lol/app/help.hpp"

#include "lol/ui/text.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string_view>
#include <utility>

namespace lol::app {

namespace {

enum class Group : std::uint8_t { work, model, session };

struct Own {
    Group group;
    std::string_view name;
    std::string_view takes;
    std::string_view does;
};

// The most used first, as the list under `/` has them.
constexpr std::array kOwn{
    Own{Group::work, "goal", "<goal>", "work until it is done: a judge checks before it ends"},
    Own{Group::work, "feature", "<goal>", "the same, straight to the build and the merged PR"},
    Own{Group::work, "planx", "<goal>", "plan only, written to docs/plans/"},
    Own{Group::model,
        "model",
        "[name]",
        "pick the model; alone: the list, by subscription and API"},
    Own{Group::model, "effort", "[level]", "how much it thinks: auto, or from off to max"},
    Own{Group::session, "resume", "[n]", "go on with an earlier session"},
    Own{Group::session, "status", "", "how far the run is"},
    Own{Group::session, "help", "", "every command, and the keys"},
    Own{Group::model, "usage", "", "tokens, cost, and what is left of your accounts"},
    Own{Group::session, "clear", "", "start a new session"},
    Own{Group::session, "compact", "", "shorten the conversation now"},
    Own{Group::session,
        "autocompact",
        "[N%]",
        "when it does that by itself: a percentage, auto or off"},
    Own{Group::work, "init", "[idea]", "write this repo's CLAUDE.md, or start a repo from an idea"},
    Own{Group::session, "mcp", "", "the MCP servers"},
    Own{Group::session, "bug", "[text]", "write a bug report; nothing is sent"},
    Own{Group::session, "exit", "", "leave; lol -c goes on later"},
};

struct Key {
    std::string_view key;
    std::string_view does;
};

constexpr std::array kKeys{
    Key{"Esc", "stop; a run waits for your next line"},
    Key{"Ctrl-C twice", "leave"},
    Key{"Up, Ctrl-R", "what you typed before, or search it"},
    Key{"Ctrl-J, Ctrl-Z", "a new line in the prompt, or its last change undone"},
    Key{"Ctrl-O, Ctrl-T", "the last tool calls, or all agents"},
    Key{"Ctrl-S", "how far the run is, in four lines"},
    Key{"@path", "attach a file; @agent text: write to one helper"},
    Key{"!command", "run a command yourself; the agent sees its output"},
};

// Of a skill that says when to use it, what it does: its first sentence.
std::string_view first_sentence(std::string_view text) {
    text = text.substr(0, text.find('\n'));
    const auto end = text.find(". ");
    return end == std::string_view::npos ? text : text.substr(0, end);
}

std::string usage_of(const ui::Command& c) {
    return std::format("/{}{}{}", c.name, c.takes.empty() ? "" : " ", c.takes);
}

ui::Command listed(const Own& own) {
    return {.name = std::string{own.name},
            .takes = std::string{own.takes},
            .does = std::string{own.does}};
}

ui::Command listed(const FileCommand& file) {
    return {.name = file.name, .takes = file.takes, .does = std::string{first_sentence(file.does)}};
}

} // namespace

std::vector<ui::Command> command_list(std::span<const FileCommand> files) {
    std::vector<ui::Command> out;
    for (const auto& own : kOwn) {
        out.push_back(listed(own));
    }
    for (const auto& file : files) {
        // Only what the prompt can hold as it is, and once.
        const bool typeable = file.name.find_first_of(" \n") == std::string::npos &&
                              ui::text::sanitize(file.name) == file.name;
        if (typeable && !std::ranges::contains(kOwn, file.name, &Own::name)) {
            out.push_back(listed(file));
        }
    }
    return out;
}

std::vector<std::string>
help_rows(std::span<const FileCommand> files, std::size_t width, const ui::Style& style) {
    std::vector<std::string> out;
    const auto head = [&](std::string_view text) {
        out.push_back(" " + style.paint(ui::Tone::bold, ui::text::truncate(text, width - 1)));
    };
    const auto row = [&](std::string_view usage, std::string_view does) {
        out.push_back(ui::command_row(usage, does, ui::kUsageCols, width, style));
    };
    head("Type what you want: lol does it and stops. The commands do more:");
    for (const auto& [group, title] : {std::pair{Group::work, "work"},
                                       std::pair{Group::model, "model"},
                                       std::pair{Group::session, "session"}}) {
        head(title);
        for (const auto& own : kOwn) {
            if (own.group == group) {
                const auto c = listed(own);
                row(usage_of(c), c.does);
            }
        }
    }
    if (!files.empty()) {
        head("from files (.claude/ and lol's skills)");
        for (const auto& file : files) {
            const auto c = listed(file);
            row(usage_of(c), c.does);
        }
    }
    head("keys");
    for (const auto& k : kKeys) {
        row(k.key, k.does);
    }
    return out;
}

} // namespace lol::app
