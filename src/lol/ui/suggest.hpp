#pragma once

#include "lol/ui/style.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The list under the prompt while a `/command` is typed (10-ui § The list under `/`): which rows
// fit what is typed, and how they show. Pure: the Repl has the keys, the Screen the rows.
namespace lol::ui {

// NOLINTBEGIN(readability-redundant-member-init)
struct Command {
    struct Word { // one it takes: `/effort high`
        std::string word{};
        std::string means{};
        bool now = false; // it holds now

        friend bool operator==(const Word&, const Word&) = default;
    };

    std::string name{};  // without the slash
    std::string takes{}; // `<goal>`: it needs one; `[name]`: it may have one
    std::string does{};
    std::vector<Word> words{}; // those it knows

    friend bool operator==(const Command&, const Command&) = default;
};

// NOLINTEND(readability-redundant-member-init)

// `   /goal <goal>     work until …`, as the list and `/help` show it: `usage` whole, and beside
// it, from column `cols` on, what it does, as far as that fits.
[[nodiscard]] std::string command_row(std::string_view usage,
                                      std::string_view does,
                                      std::size_t cols,
                                      std::size_t width,
                                      const Style& style,
                                      bool marked = false);

inline constexpr std::size_t kUsageCols = 22; // `   /autocompact [N%]  `
inline constexpr std::size_t kSuggestedRows = 8;

class CommandList {
public:
    CommandList() = default; // none

    // What of `commands` fits `input`, the line as typed so far: names until the first blank, then
    // the words of the one it names. Of those that fit equally well the first is the first.
    CommandList(std::string_view input, std::span<const Command> commands);

    [[nodiscard]] bool empty() const noexcept { return rows_.empty(); }

    // These need a list that is not empty.
    void up() noexcept { marked_ -= marked_ > 0 ? 1UZ : 0UZ; }

    void down() noexcept { marked_ += marked_ + 1 < rows_.size() ? 1UZ : 0UZ; }

    // The line with the marked one in it: `/goal`, `/effort high`.
    [[nodiscard]] const std::string& line() const noexcept { return rows_[marked_].line; }

    // The same as Tab leaves it: a blank after a command's name.
    [[nodiscard]] std::string completed() const;

    // The marked one cannot run alone: it takes something more.
    [[nodiscard]] bool needs_more() const noexcept { return rows_[marked_].needs_more; }

    // At most `room` rows, the marked one among them; the last one says how many are cut off.
    [[nodiscard]] std::vector<std::string>
    render(std::size_t width, std::size_t room, const Style& style) const;

    friend bool operator==(const CommandList&, const CommandList&) = default;

private:
    struct Row {
        std::string line;
        std::string usage;
        std::string does;
        bool needs_more = false;

        friend bool operator==(const Row&, const Row&) = default;
    };

    std::vector<Row> rows_;
    std::size_t marked_ = 0;
    std::size_t cols_ = kUsageCols;
    bool names_ = true; // of commands; else one's words
};

} // namespace lol::ui
