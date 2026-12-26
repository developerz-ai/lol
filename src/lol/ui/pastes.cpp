#include "lol/ui/pastes.hpp"

#include "lol/ui/text.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <utility>

namespace lol::ui {

namespace {

constexpr std::string_view kMarkStart = "[pasted #";

// Length of the escape sequence at `s[0]` (an ESC). One that is cut or never ends is only its ESC:
// the text behind it must not go with it.
std::size_t escape_len(std::string_view s) noexcept {
    const auto skip = [s](std::size_t i, char from, char to) {
        while (i < s.size() && s[i] >= from && s[i] <= to) {
            ++i;
        }
        return i;
    };
    if (s.size() < 2) {
        return 1;
    }
    if (s[1] == '[') {
        const auto end = skip(2, ' ', '?');
        return end < s.size() && s[end] >= '@' && s[end] <= '~' ? end + 1 : 1;
    }
    if (std::string_view{"]PX^_"}.contains(s[1])) { // a string, up to BEL or ESC backslash
        const auto end = s.find_first_of("\a\x1b\r\n", 2);
        if (end == std::string_view::npos) {
            return 1;
        }
        if (s[end] == '\a') {
            return end + 1;
        }
        return s.substr(end).starts_with("\x1b\\") ? end + 2 : 1;
    }
    const auto end = skip(1, ' ', '/');
    return end > 1 && end < s.size() && s[end] >= '0' && s[end] <= '~' ? end + 1 : 1;
}

// `s` as text::sanitize() has it, but for the characters that reorder text: those stay.
std::string sanitized(std::string_view s) {
    std::string out;
    while (!s.empty()) {
        const auto at = std::min(text::find_reordering(s), s.size());
        out += text::sanitize(s.substr(0, at));
        out += s.substr(at, 3);
        s.remove_prefix(std::min(at + 3, s.size()));
    }
    return out;
}

std::size_t line_count(std::string_view text) noexcept {
    const auto breaks = static_cast<std::size_t>(std::ranges::count(text, '\n'));
    return breaks + (text.empty() || text.ends_with('\n') ? 0 : 1);
}

} // namespace

std::string clean_paste(std::string_view bytes) {
    std::string out;
    out.reserve(bytes.size());
    std::size_t i = 0;
    while (i < bytes.size()) {
        const auto c = static_cast<unsigned char>(bytes[i]);
        if (c >= 0x80) {
            auto end = i;
            while (end < bytes.size() && static_cast<unsigned char>(bytes[end]) >= 0x80) {
                ++end;
            }
            out += sanitized(bytes.substr(i, end - i));
            i = end;
            continue;
        }
        if (c == 0x1B) {
            i += escape_len(bytes.substr(i));
            continue;
        }
        if (c == '\r') {
            out += '\n';
            i += bytes.substr(i).starts_with("\r\n") ? 2U : 1U;
            continue;
        }
        if ((c >= 0x20 && c != 0x7F) || c == '\n' || c == '\t') {
            out += bytes[i];
        }
        ++i;
    }
    return out;
}

std::string Pastes::keep(std::string text) {
    const auto lines = line_count(text);
    const auto characters = std::ranges::count_if(
        text, [](char c) { return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U; });
    auto mark = std::format("{}{}: {}]",
                            kMarkStart,
                            pastes_.size() + 1,
                            lines > 1 ? std::format("{} lines", lines)
                                      : std::format("{} characters", characters));
    pastes_.push_back({.mark = mark, .text = std::move(text)});
    return mark;
}

std::optional<std::pair<std::size_t, const Pastes::Paste*>>
Pastes::find(std::string_view line) const {
    for (auto at = line.find(kMarkStart); at != std::string_view::npos;
         at = line.find(kMarkStart, at + 1)) {
        const auto paste = std::ranges::find_if(
            pastes_, [rest = line.substr(at)](const Paste& p) { return rest.starts_with(p.mark); });
        if (paste != pastes_.end()) {
            return std::pair{at, &*paste};
        }
    }
    return std::nullopt;
}

std::vector<Pastes::Piece> Pastes::pieces(std::string_view line) const {
    std::vector<Piece> out;
    const auto add = [&out](std::string_view text, bool pasted) {
        if (!text.empty()) {
            out.push_back({.text = std::string{text}, .pasted = pasted});
        }
    };
    while (const auto found = find(line)) {
        const auto& [at, paste] = *found;
        add(line.substr(0, at), false);
        add(paste->text, true);
        line.remove_prefix(at + paste->mark.size());
    }
    add(line, false);
    return out;
}

std::string Pastes::expand(std::string_view line) const {
    std::string out;
    for (const auto& piece : pieces(line)) {
        out += piece.text;
    }
    return out;
}

std::string Pastes::expand_marked(std::string_view line) const {
    constexpr std::string_view kBlanks = " \n";
    const auto first = find(line);
    if (!first) {
        return std::string{line};
    }
    const auto after = line.substr(first->first + first->second->mark.size());
    if (line.substr(0, first->first).find_first_not_of(kBlanks) == std::string_view::npos &&
        after.find_first_not_of(kBlanks) == std::string_view::npos) {
        return first->second->text;
    }
    std::string out;
    while (const auto found = find(line)) {
        const auto& [at, paste] = *found;
        const auto before = line.substr(0, at);
        out += before.substr(0, before.find_last_not_of(' ') + 1);
        const auto number = static_cast<std::size_t>(paste - pastes_.data()) + 1;
        out += std::format("{}<pasted #{}>\n{}{}</pasted #{}>",
                           out.empty() || out.ends_with('\n') ? "" : "\n",
                           number,
                           paste->text,
                           paste->text.empty() || paste->text.ends_with('\n') ? "" : "\n",
                           number);
        line.remove_prefix(at + paste->mark.size());
        line.remove_prefix(std::min(line.find_first_not_of(' '), line.size()));
        out += line.empty() || line.starts_with('\n') ? "" : "\n";
    }
    return out += line;
}

bool shows_whole(std::string_view text) noexcept {
    constexpr std::size_t kLines = 3;
    constexpr std::size_t kBytes = 400;
    return text.size() <= kBytes && line_count(text) <= kLines && !text.contains('\t') &&
           !text.contains(kMarkStart) && text::find_reordering(text) == std::string_view::npos;
}

} // namespace lol::ui
