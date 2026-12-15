#include "lol/prompt/render.hpp"

#include <algorithm>
#include <format>
#include <optional>

namespace lol::prompt {

namespace {

bool is_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

struct Placeholder {
    std::size_t begin = 0; // index of the first `{`
    std::size_t end = 0;   // one past the last `}`
    std::string_view name;
};

// Next `{{name}}` at or after `from`; `{{` not followed by a name and `}}` is plain text.
std::optional<Placeholder> next_placeholder(std::string_view text, std::size_t from) {
    for (auto open = text.find("{{", from); open != std::string_view::npos;
         open = text.find("{{", open + 1)) {
        auto name_begin = open + 2;
        auto name_end = name_begin;
        while (name_end < text.size() && is_name_char(text[name_end])) {
            ++name_end;
        }
        if (name_end > name_begin && text.substr(name_end, 2) == "}}") {
            return Placeholder{open, name_end + 2, text.substr(name_begin, name_end - name_begin)};
        }
    }
    return std::nullopt;
}

} // namespace

std::expected<std::string, RenderError> render(std::string_view tmpl, std::span<const Var> vars) {
    std::string out;
    out.reserve(tmpl.size());
    std::size_t pos = 0;
    while (auto ph = next_placeholder(tmpl, pos)) {
        auto var = std::ranges::find(vars, ph->name, &Var::first);
        if (var == vars.end()) {
            return std::unexpected(
                RenderError{std::format("unknown placeholder {{{{{}}}}}", ph->name)});
        }
        out.append(tmpl.substr(pos, ph->begin - pos));
        out.append(var->second);
        pos = ph->end;
    }
    out.append(tmpl.substr(pos));
    return out;
}

std::vector<std::string_view> placeholders(std::string_view tmpl) {
    std::vector<std::string_view> names;
    std::size_t pos = 0;
    while (auto ph = next_placeholder(tmpl, pos)) {
        if (std::ranges::find(names, ph->name) == names.end()) {
            names.push_back(ph->name);
        }
        pos = ph->end;
    }
    return names;
}

} // namespace lol::prompt
