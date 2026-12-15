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

// A YAML scalar's value: quotes removed and decoded (`\"`, `\\`, `\n`, `\t` in double quotes;
// `''` in single quotes); a plain scalar as written.
std::string unquote(std::string_view s) {
    s = trim(s);
    if (s.size() < 2 || (s.front() != '"' && s.front() != '\'') || s.back() != s.front()) {
        return std::string(s);
    }
    const char q = s.front();
    s = s.substr(1, s.size() - 2);
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (q == '"' && s[i] == '\\' && i + 1 < s.size()) {
            const char e = s[++i];
            out += e == 'n' ? '\n' : e == 't' ? '\t' : e;
        } else if (q == '\'' && s[i] == '\'' && i + 1 < s.size() && s[i + 1] == '\'') {
            out += '\'';
            ++i;
        } else {
            out += s[i];
        }
    }
    return out;
}

// The value without a trailing YAML comment: `#` at the start or after a space, outside quotes.
std::string_view strip_comment(std::string_view s) {
    char quote = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (quote != 0) {
            if (c == '\\' && quote == '"') {
                ++i; // an escaped character, never the closing quote
            } else if (c == quote) {
                quote = 0;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) {
            return trim(s.substr(0, i));
        }
    }
    return trim(s);
}

// Splits at commas outside quotes, `{…}` groups and `[…]` classes: `"a,b", c` → {a,b ; c},
// `**/*.{ts,tsx}` and `src/file[ab,].ts` stay one glob each.
std::vector<std::string> split_commas(std::string_view raw) {
    std::vector<std::string> out;
    auto flush = [&](std::size_t from, std::size_t to) {
        auto item = unquote(raw.substr(from, to - from));
        if (!item.empty()) {
            out.push_back(std::move(item));
        }
    };
    std::size_t start = 0;
    int depth = 0;
    bool in_class = false;
    char quote = 0;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (quote != 0) {
            if (c == quote) {
                quote = 0;
            }
        } else if (in_class) {
            in_class = c != ']'; // a class ends at its `]`; nothing inside it splits
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '[') {
            in_class = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}' && depth > 0) {
            --depth;
        } else if (c == ',' && depth == 0) {
            flush(start, i);
            start = i + 1;
        }
    }
    flush(start, raw.size());
    return out;
}

// `[a, "b", c]` → {a, b, c}, listed; anything else is one scalar (descriptions keep their
// commas).
Frontmatter::Field field_of(std::string key, std::string_view raw) {
    raw = strip_comment(raw);
    if (raw.empty()) {
        return {std::move(key), {}, false};
    }
    if (raw.front() == '[' && raw.back() == ']') {
        return {std::move(key), split_commas(raw.substr(1, raw.size() - 2)), true};
    }
    return {std::move(key), {unquote(raw)}, false};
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
    auto it = std::ranges::find(fields, key, &Field::key);
    if (it == fields.end() || it->values.empty()) {
        return std::nullopt;
    }
    std::string joined;
    for (const auto& v : it->values) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += v;
    }
    return joined;
}

std::vector<std::string> Frontmatter::list(std::string_view key) const {
    auto it = std::ranges::find(fields, key, &Field::key);
    if (it == fields.end()) {
        return {};
    }
    // A scalar list (`tools: read, grep`, Copilot's `applyTo: "*.ts,*.tsx"`) is written
    // comma-separated by hand; a YAML list's entries are already split and stay whole.
    if (!it->listed && it->values.size() == 1) {
        return split_commas(it->values.front());
    }
    return it->values;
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
            fields.back().values.push_back(unquote(strip_comment(t.substr(2))));
            fields.back().listed = true;
            continue;
        }
        auto colon = t.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        fields.push_back(field_of(std::string(trim(t.substr(0, colon))), t.substr(colon + 1)));
    }
    return fm; // no closing fence: not frontmatter, the whole text is body
}

} // namespace lol::agent
