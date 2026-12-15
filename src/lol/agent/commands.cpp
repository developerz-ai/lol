#include "lol/agent/commands.hpp"

#include "lol/agent/files.hpp"
#include "lol/prompt/render.hpp"

#include <array>
#include <format>
#include <system_error>

namespace lol::agent {

namespace fs = std::filesystem;

namespace {

// Appended to a repo's own `feature`/`planx`/`init`: the doctrine a repo file cannot drop.
constexpr std::string_view kFooter =
    "\n\n---\nlol: never ask the user a question; decide, record the decision and why, continue. "
    "End with the final report in the shape from the system prompt.";
constexpr std::string_view kJudgedFooter =
    "\nCall done_when first with the checkable done-when list: the judge holds you to it after "
    "every turn.";

std::string_view trim(std::string_view s) {
    auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) {
        return {};
    }
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

void replace_all(std::string& text, std::string_view from, std::string_view to) {
    for (auto pos = text.find(from); pos != std::string::npos;
         pos = text.find(from, pos + to.size())) {
        text.replace(pos, from.size(), to);
    }
}

bool path_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-' || c == '.' || c == '/' || c == '~';
}

std::expected<std::string, std::string> file_block(const fs::path& root, std::string_view rel) {
    auto p = root / rel;
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) {
        return std::unexpected(std::format("@{}: no such file", rel));
    }
    auto text = read_text(p);
    if (!text) {
        return std::unexpected(text.error());
    }
    return std::format("<file path=\"{}\">\n{}\n</file>", rel, *text);
}

// Replaces each `open … close` span (e.g. "!`" … "`") using `fn` on the inner text.
template <typename Fn>
boost::asio::awaitable<std::expected<std::string, std::string>>
replace_spans(std::string text, std::string_view open, char close, Fn fn) {
    std::string out;
    std::size_t pos = 0;
    for (;;) {
        auto at = text.find(open, pos);
        if (at == std::string::npos) {
            break;
        }
        auto end = text.find(close, at + open.size());
        if (end == std::string::npos) {
            break;
        }
        out.append(text, pos, at - pos);
        auto inner = std::string_view(text).substr(at + open.size(), end - at - open.size());
        auto value = co_await fn(inner);
        if (!value) {
            co_return std::unexpected(value.error());
        }
        out += *value;
        pos = end + 1;
    }
    out.append(text, pos);
    co_return out;
}

} // namespace

std::vector<std::string> split_args(std::string_view args) {
    std::vector<std::string> out;
    std::string cur;
    bool in_word = false;
    char quote = 0;
    for (std::size_t i = 0; i < args.size(); ++i) {
        char c = args[i];
        if (c == '\\' && i + 1 < args.size() && quote != '\'') {
            cur += args[++i];
            in_word = true;
        } else if (quote != 0) {
            if (c == quote) {
                quote = 0;
            } else {
                cur += c;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
            in_word = true;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            if (in_word) {
                out.push_back(std::move(cur));
                cur.clear();
                in_word = false;
            }
        } else {
            cur += c;
            in_word = true;
        }
    }
    if (in_word) {
        out.push_back(std::move(cur));
    }
    return out;
}

Invocation parse_input(std::string_view line, const imports::CommandCatalog& catalog) {
    line = trim(line);
    if (!line.starts_with('/')) {
        return Invocation{Invocation::Kind::goal, {}, std::string(line)};
    }
    auto space = line.find_first_of(" \t\n");
    auto name = std::string(
        line.substr(1, space == std::string_view::npos ? std::string_view::npos : space - 1));
    auto args =
        space == std::string_view::npos ? std::string{} : std::string(trim(line.substr(space)));
    using K = Invocation::Kind;
    if (name == "goal") {
        return Invocation{K::goal, name, args};
    }
    if (name == "feature") {
        return Invocation{K::feature, name, args};
    }
    if (name == "planx") {
        return Invocation{K::planx, name, args};
    }
    if (name == "init") {
        return Invocation{K::init, name, args};
    }
    if (name == "compact") {
        return Invocation{K::compact, name, args};
    }
    if (name == "autocompact") {
        return Invocation{K::autocompact, name, args};
    }
    if (catalog.find(name) != nullptr) {
        return Invocation{K::repo, name, args};
    }
    return Invocation{K::unknown, name, args};
}

namespace {

// A command file's `!cmd`: its trimmed output, plus the exit code when it failed.
boost::asio::awaitable<std::expected<std::string, std::string>>
shell_span(std::string command_name, Shell& shell, fs::path root, std::string cmd) {
    auto r = co_await shell.run(cmd, root);
    if (!r) {
        co_return std::unexpected(
            std::format("{}: `{}` could not run: {}", command_name, cmd, r.error()));
    }
    auto out = std::string(trim(r->output));
    if (r->exit_code != 0) {
        out += std::format("\n(exit {})", r->exit_code);
    }
    co_return out;
}

} // namespace

boost::asio::awaitable<std::expected<std::string, std::string>>
expand_command(const imports::CommandDef& def, std::string_view args, Shell& shell, fs::path root) {
    std::string text = def.body;
    auto run = [&](std::string_view cmd) {
        return shell_span(def.name, shell, root, std::string(cmd));
    };

    if (def.syntax == imports::CommandDef::Syntax::gemini_toml) {
        if (text.find("{{args}}") != std::string::npos) {
            replace_all(text, "{{args}}", args);
        } else if (!args.empty()) {
            text += std::format("\n\n{}", args);
        }
        auto shelled = co_await replace_spans(std::move(text), "!{", '}', run);
        if (!shelled) {
            co_return shelled;
        }
        co_return co_await replace_spans(std::move(*shelled), "@{", '}', [&](std::string_view rel) {
            return ready(file_block(root, trim(rel)));
        });
    }

    // Markdown (Claude Code, opencode, Codex, Cursor, lol).
    const bool positional = [&] {
        for (char d = '1'; d <= '9'; ++d) {
            if (text.find(std::string{'$', d}) != std::string::npos) {
                return true;
            }
        }
        return false;
    }();
    const bool whole = text.find("$ARGUMENTS") != std::string::npos;
    replace_all(text, "$ARGUMENTS", args);
    if (positional) {
        auto parts = split_args(args);
        for (char d = '9'; d >= '1'; --d) {
            auto idx = static_cast<std::size_t>(d - '1');
            replace_all(text, std::string{'$', d}, idx < parts.size() ? parts[idx] : std::string{});
        }
    }
    if (!whole && !positional && !args.empty()) {
        text += std::format("\n\nARGUMENTS: {}", args);
    }
    auto shelled = co_await replace_spans(std::move(text), "!`", '`', run);
    if (!shelled) {
        co_return shelled;
    }
    // `@path`: at a word start, and only when the file exists (emails and handles stay text).
    std::string out;
    std::string_view src = *shelled;
    std::size_t pos = 0;
    while (pos < src.size()) {
        auto at = src.find('@', pos);
        if (at == std::string_view::npos) {
            break;
        }
        auto end = at + 1;
        while (end < src.size() && path_char(src[end])) {
            ++end;
        }
        auto rel = src.substr(at + 1, end - at - 1);
        while (rel.ends_with('.')) {
            rel.remove_suffix(1);
            --end;
        }
        const bool word_start =
            at == 0 || src[at - 1] == ' ' || src[at - 1] == '\n' || src[at - 1] == '\t';
        auto block = word_start && !rel.empty()
                         ? file_block(root, rel)
                         : std::expected<std::string, std::string>(std::unexpected(""));
        out.append(src.substr(pos, at - pos));
        if (block) {
            out += *block;
            pos = end;
        } else {
            out += '@';
            pos = at + 1;
        }
    }
    out.append(src.substr(pos));
    co_return out;
}

boost::asio::awaitable<std::expected<Prepared, std::string>>
prepare(const Invocation& inv,
        const prompt::Library& library,
        const imports::CommandCatalog& catalog,
        Shell& shell,
        fs::path root,
        std::string_view scratch_dir) {
    using K = Invocation::Kind;
    Prepared p;
    switch (inv.kind) {
    case K::goal:
        if (inv.args.empty()) {
            co_return std::unexpected("nothing to do: type a goal");
        }
        p.prompt = inv.args;
        p.goal = inv.args;
        p.judged = true; // a plain goal is /goal: the judge keeps it going (docs/idea/04)
        co_return p;
    case K::feature:
    case K::planx:
    case K::init: {
        p.goal = inv.args.empty() ? std::string("/") + inv.name : inv.args;
        p.judged = inv.kind == K::feature;
        if (const auto* own = catalog.find(inv.name)) {
            auto body = co_await expand_command(*own, inv.args, shell, root);
            if (!body) {
                co_return std::unexpected(body.error());
            }
            p.prompt = std::move(*body);
            p.prompt += kFooter;
            if (p.judged) {
                p.prompt += kJudgedFooter;
            }
            p.model = own->model;
            co_return p;
        }
        auto tmpl = library.get(std::format("prompts/commands/{}.md", inv.name));
        if (!tmpl) {
            co_return std::unexpected(
                std::format("prompts/commands/{}.md is not embedded", inv.name));
        }
        std::array vars{prompt::Var{"args", inv.args}, prompt::Var{"scratch_dir", scratch_dir}};
        auto text = prompt::render(*tmpl, vars);
        if (!text) {
            co_return std::unexpected(text.error().message);
        }
        p.prompt = std::move(*text);
        co_return p;
    }
    case K::repo: {
        const auto* def = catalog.find(inv.name);
        if (def == nullptr) {
            co_return std::unexpected(std::format("/{}: no such command", inv.name));
        }
        auto body = co_await expand_command(*def, inv.args, shell, root);
        if (!body) {
            co_return std::unexpected(body.error());
        }
        p.prompt = std::move(*body);
        p.goal = std::format("/{} {}", inv.name, inv.args);
        p.model = def->model;
        co_return p;
    }
    case K::compact:
    case K::autocompact:
    case K::unknown:
        break;
    }
    co_return std::unexpected(std::format("/{} is not a prompt", inv.name));
}

} // namespace lol::agent
