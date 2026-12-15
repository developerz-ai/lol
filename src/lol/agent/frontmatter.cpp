#include "lol/agent/frontmatter.hpp"

#include <algorithm>

namespace lol::agent {

namespace {

std::string_view trim(std::string_view s) {
    const auto ws = " \t\r";
    auto b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) {
        return {};
    }
    return s.substr(b, s.find_last_not_of(ws) - b + 1);
}

std::string unquote(std::string_view s) {
    s = trim(s);
    if (s.size() >= 2 && (s.front() == '"' || s.front() == '\'') && s.back() == s.front()) {
        s = s.substr(1, s.size() - 2);
    }
    return std::string(s);
}

std::vector<std::string> split_commas(std::string_view raw) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= raw.size()) {
        auto comma = raw.find(',', pos);
        auto item = unquote(raw.substr(pos, comma - pos));
        if (!item.empty()) {
            out.push_back(std::move(item));
        }
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return out;
}

// `[a, "b", c]` → {a, b, c}; anything else is one scalar (descriptions keep their commas).
std::vector<std::string> values_of(std::string_view raw) {
    raw = trim(raw);
    if (raw.empty()) {
        return {};
    }
    if (raw.front() == '[' && raw.back() == ']') {
        return split_commas(raw.substr(1, raw.size() - 2));
    }
    return {unquote(raw)};
}

// One line of `text` starting at `pos`; advances `pos` past its newline.
std::string_view take_line(std::string_view text, std::size_t& pos) {
    auto nl = text.find('\n', pos);
    auto line = text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
    pos = nl == std::string_view::npos ? text.size() : nl + 1;
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    return line;
}

} // namespace

std::optional<std::string> Frontmatter::get(std::string_view key) const {
    auto it =
        std::ranges::find(fields, key, [](const auto& f) -> std::string_view { return f.first; });
    if (it == fields.end() || it->second.empty()) {
        return std::nullopt;
    }
    std::string joined;
    for (const auto& v : it->second) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += v;
    }
    return joined;
}

std::vector<std::string> Frontmatter::list(std::string_view key) const {
    auto it =
        std::ranges::find(fields, key, [](const auto& f) -> std::string_view { return f.first; });
    if (it == fields.end()) {
        return {};
    }
    // A scalar list (`tools: read, grep`) is written comma-separated by hand.
    if (it->second.size() == 1) {
        return split_commas(it->second.front());
    }
    return it->second;
}

Frontmatter parse_frontmatter(std::string_view text) {
    Frontmatter fm{{}, text};
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);
        fm.body = text;
    }
    std::size_t pos = 0;
    if (trim(take_line(text, pos)) != "---") {
        return fm;
    }
    decltype(fm.fields) fields;
    while (pos < text.size()) {
        auto line = take_line(text, pos);
        if (trim(line) == "---") {
            fm.fields = std::move(fields);
            fm.body = text.substr(pos);
            return fm;
        }
        auto t = trim(line);
        if (t.empty() || t.front() == '#') {
            continue;
        }
        if (t.starts_with("- ") && !fields.empty()) {
            fields.back().second.push_back(unquote(t.substr(2)));
            continue;
        }
        auto colon = t.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        fields.emplace_back(std::string(trim(t.substr(0, colon))), values_of(t.substr(colon + 1)));
    }
    return fm; // no closing fence: not frontmatter, the whole text is body
}

} // namespace lol::agent
