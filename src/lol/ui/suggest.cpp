#include "lol/ui/suggest.hpp"

#include "lol/ui/list_view.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <utility>

namespace lol::ui {

namespace {

// How what is typed so far fits a name, the best first.
enum class Fits : std::uint8_t { whole, start, inside, no };

Fits fits(std::string_view name, std::string_view typed) {
    const auto at = name.find(typed);
    return name == typed                  ? Fits::whole
           : at == 0                      ? Fits::start
           : at != std::string_view::npos ? Fits::inside
                                          : Fits::no;
}

// `5` is no beginning of `50%` but a number of its own.
Fits word_fits(std::string_view word, std::string_view typed) {
    const auto how = fits(word, typed);
    const bool number = !word.empty() && word.front() >= '0' && word.front() <= '9';
    return number && !typed.empty() && how != Fits::whole ? Fits::no : how;
}

// What a file says, safe to show in one row.
std::string first_line(std::string_view said) {
    return text::sanitize(said.substr(0, said.find('\n')));
}

} // namespace

std::string command_row(std::string_view usage,
                        std::string_view does,
                        std::size_t cols,
                        std::size_t width,
                        const Style& style,
                        bool marked) {
    constexpr std::size_t kLead = 3;      // ` ▸ `
    constexpr std::size_t kLeastDoes = 8; // columns that still say something
    const auto name = first_line(usage);
    const auto lead = marked ? " " + style.paint(Tone::cyan, "▸") + " " : std::string(kLead, ' ');
    const auto shown = lead + (marked ? style.paint(Tone::bold, name) : name);
    const auto used = kLead + text::width(name);
    const auto at = std::max(used + 2, cols);
    if (does.empty() || at + kLeastDoes > width) { // the name is what one has to type
        return shown;
    }
    return shown + std::string(at - used, ' ') +
           style.paint(Tone::dim, text::truncate(first_line(does), width - at));
}

CommandList::CommandList(std::string_view input, std::span<const Command> commands) {
    if (!input.starts_with('/') || input.contains('\n')) {
        return;
    }
    constexpr std::array kBestFirst{Fits::whole, Fits::start, Fits::inside};
    const auto blank = input.find(' ');
    if (blank == std::string_view::npos) {
        const auto typed = input.substr(1);
        for (const auto how : kBestFirst) {
            for (const auto& c : commands) {
                if (fits(c.name, typed) == how) {
                    rows_.push_back({.line = "/" + c.name,
                                     .usage = std::format(
                                         "/{}{}{}", c.name, c.takes.empty() ? "" : " ", c.takes),
                                     .does = c.does,
                                     .needs_more = c.takes.starts_with('<')});
                }
            }
        }
        return;
    }
    const auto named = std::ranges::find(commands, input.substr(1, blank - 1), &Command::name);
    if (named == commands.end()) {
        return;
    }
    names_ = false;
    cols_ = 0;
    const auto typed = input.substr(blank + 1);
    for (const auto how : kBestFirst) {
        for (const auto& w : named->words) {
            if (word_fits(w.word, typed) == how) {
                if (w.now && typed.empty()) {
                    marked_ = rows_.size();
                }
                rows_.push_back({.line = std::format("/{} {}", named->name, w.word),
                                 .usage = (w.now ? "✓ " : "  ") + w.word,
                                 .does = w.means});
                cols_ = std::max(cols_, text::width(rows_.back().usage) + 5);
            }
        }
    }
}

std::string CommandList::completed() const {
    return line() + (names_ ? " " : "");
}

std::vector<std::string>
CommandList::render(std::size_t width, std::size_t room, const Style& style) const {
    if (rows_.empty() || room == 0) {
        return {};
    }
    std::vector<ListLine> lines;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        lines.push_back({.kind = ListLine::Kind::row, .n = i});
    }
    const auto view = lines_in_view(lines, marked_, std::min(room, kSuggestedRows + 1));
    std::vector<std::string> out;
    for (const auto& l : view.lines) {
        const auto& row = rows_[l.n];
        out.push_back(command_row(row.usage, row.does, cols_, width, style, l.n == marked_));
    }
    if (!view.below.empty() && out.size() < room) {
        out.push_back(style.paint(Tone::dim, std::format("   ↓ {} more", view.below.size())));
    }
    return out;
}

} // namespace lol::ui
