#include "lol/agent/commands.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/frontmatter.hpp"
#include "lol/prompt/render.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <set>
#include <vector>

namespace lol::agent {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kGoalPrompt = "prompts/commands/goal.md";

// Appended to a repo's local `/lfeature`, `/lplanx`, `/linit`, `/lgoal`, with the report of
// kGoalPrompt: the doctrine a repo file cannot drop.
constexpr std::string_view kFooter =
    "\n\n---\nlol: this is a run: go on until the whole request is done. Questions go through "
    "`ask`, before your first change; after it, decide, say why in the report, continue.\n\n";
constexpr std::string_view kJudgedFooter =
    "\n\nRecord the done-when list with `done_when` once you have looked at the repo, before the "
    "first change: the judge holds you to it after every turn.";

// `text` from its heading `## <title>` up to the next one; empty without it.
std::string_view section(std::string_view text, std::string_view title) {
    const auto from = text.find(std::format("## {}\n", title));
    if (from == std::string_view::npos) {
        return {};
    }
    return text.substr(from, text.find("\n## ", from) - from);
}

bool path_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-' || c == '.' || c == '/' || c == '~';
}

// What `@path` may pull into one prompt: whole small files, a bounded head of a big one.
constexpr std::size_t kIncludeCap = std::size_t{256} * 1024;
constexpr std::size_t kIncludeTotalCap = std::size_t{1024} * 1024;

// `@path` as a <file> block, read no further than the per-file cap and what is left of the
// command's total (`budget`, decremented). A cut file says so, with its size. The file is opened
// once and checked from that descriptor (read_head_inside): `@/etc/…`, `@../…`, a symlink out of
// the repo, or a path swapped after a check is never included. A missing file is an error for a
// Gemini `@{…}`; for a Markdown `@ref` (`optional`) the reference stays as written.
std::expected<std::string, std::string>
file_block(const fs::path& root, std::string_view rel, std::size_t& budget, bool optional) {
    auto head = read_head_inside(root, rel, std::min(kIncludeCap, budget));
    if (!head) {
        switch (head.error().kind) {
        case ContainedError::Kind::missing:
            if (optional) {
                return std::format("@{}", rel);
            }
            return std::unexpected(std::format("@{}: no such file", rel));
        case ContainedError::Kind::outside:
            return std::format("[@{} resolves outside the repository; not included]", rel);
        case ContainedError::Kind::io:
            break;
        }
        return std::unexpected(head.error().message);
    }
    if (tools::looks_binary(head->text)) { // as text it is only dear: `read` shows a picture
        return std::format(
            "[@{} is a binary file of {} bytes, not included: `read` opens it]", rel, head->size);
    }
    budget -= head->text.size();
    std::string note;
    if (head->text.size() < head->size) {
        note = std::format("\n[truncated: {} is {} bytes; only the first {} are included, read the "
                           "file for the rest]",
                           rel,
                           head->size,
                           head->text.size());
    }
    return std::format("<file path=\"{}\">\n{}{}\n</file>", rel, head->text, note);
}

} // namespace

std::string shell_quote(std::string_view arg) {
    std::string out = "'";
    for (char c : arg) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out += c;
        }
    }
    out += '\'';
    return out;
}

std::expected<std::string, std::string> attach_files(std::string_view text, const fs::path& root) {
    const auto typed = text.substr(0, text.find("<stdin>\n"));
    std::string blocks;
    std::set<std::string_view> seen;
    std::size_t budget = kIncludeTotalCap;
    const auto there = [&root](std::string_view rel) {
        const auto head = read_head_inside(root, rel, 0);
        return head || head.error().kind != ContainedError::Kind::missing;
    };
    for (std::size_t i = 0; i < typed.size(); ++i) {
        const bool word_start = i == 0 || std::string_view{" \t\n"}.contains(typed[i - 1]);
        if (typed[i] != '@' || !word_start) {
            continue;
        }
        // The whole word (`@app/[id].tsx`), without the punctuation the sentence put after it, or
        // else what it starts with (`@notes.txt's`).
        const auto word = typed.substr(i + 1, typed.find_first_of(" \t\n", i) - i - 1);
        auto rel = word;
        while (!rel.empty() && std::string_view{".,;:!?)]}>'\""}.contains(rel.back()) &&
               !there(rel)) {
            rel.remove_suffix(1);
        }
        if (!there(rel)) {
            const auto* const end = std::ranges::find_if_not(word, path_char);
            rel = word.substr(0, static_cast<std::size_t>(end - word.begin()));
        }
        if (rel.empty() || !there(rel) || !seen.insert(rel).second) {
            continue; // `@someone`, a decorator, a typo: a word
        }
        auto block = file_block(root, rel, budget, true);
        if (!block) {
            return std::unexpected(std::move(block.error()));
        }
        blocks += "\n" + *block;
    }
    return blocks.empty() ? std::string{text} : std::format("{}\n{}", text, blocks);
}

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

Invocation parse_input(std::string_view line,
                       const imports::CommandCatalog& catalog,
                       const tools::SkillSource* skills) {
    line = trim(line);
    if (!line.starts_with('/')) {
        return Invocation{Invocation::Kind::plain, {}, std::string(line)};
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
    if (std::ranges::contains(kHousekeeping, name)) {
        return Invocation{K::housekeeping, name, args};
    }
    if (catalog.find(name) != nullptr) {
        return Invocation{K::repo, name, args};
    }
    if (skills != nullptr && std::ranges::contains(skills->names(), name)) {
        return Invocation{K::skill, name, args};
    }
    if (name == "help" || (args.empty() && std::ranges::contains(kClearToo, name))) {
        return Invocation{K::housekeeping, name, args};
    }
    if (name.find_first_of("/.") != std::string::npos) {
        // `/src/main.cpp crashes`: a path. Known names come first: a repo's `release.v2.md`
        // is the command `/release.v2`.
        return Invocation{K::plain, {}, std::string(line)};
    }
    return Invocation{K::unknown, name, args};
}

namespace {

// Replaces every `from` in `text` with `to`.
void replace_each(std::string& text, std::string_view from, std::string_view to) {
    for (auto at = text.find(from); !from.empty() && at != std::string::npos;
         at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
}

// What may be shown of a failure: the bound command (its `set --` prefix holds the raw
// arguments) becomes the span as the template wrote it, and any argument value left (a reason
// that quotes part of the command) becomes `<arg>`.
std::string sanitize(std::string reason,
                     std::string_view bound,
                     std::string_view source,
                     const std::vector<std::string>& values) {
    replace_each(reason, bound, source);
    for (const auto& v : values) {
        replace_each(reason, v, "<arg>");
    }
    return reason;
}

// A command file's `!cmd`: its trimmed output, plus the exit code when it failed. `source` is the
// span as written in the template; errors name it, never the bound command.
boost::asio::awaitable<std::expected<std::string, std::string>>
shell_span(std::string command_name,
           Shell& shell,
           fs::path root,
           std::string cmd,
           std::string source,
           std::vector<std::string> values) {
    auto r = co_await shell.run(cmd, root);
    if (!r) {
        co_return std::unexpected(std::format("{}: `{}` could not run: {}",
                                              command_name,
                                              source,
                                              sanitize(r.error(), cmd, source, values)));
    }
    auto out = std::string(trim(r->output));
    if (r->exit_code != 0) {
        out += std::format("\n(exit {})", r->exit_code);
    }
    co_return out;
}

// One piece of a command template, found in the template text alone: argument text and
// command output are never scanned for spans, placeholders or file references.
struct Segment {
    enum class Kind : std::uint8_t { text, shell, file };
    Kind kind = Kind::text;
    std::string value;     // text: placeholders filled · shell: the command · file: the path
    std::string source{};  // shell: the span as written in the template
    bool optional = false; // file: a Markdown `@ref`, kept as written when there is no such file
};

// Where a placeholder sits: prompt text, or inside a shell span outside quotes, in double
// quotes or in single quotes.
enum class Where : std::uint8_t { text, shell, shell_double, shell_single };

// The arguments a template refers to, and whether it referred to any.
class Args {
public:
    explicit Args(std::string_view all) : all_(all), parts_(split_args(all)) {}

    // `$ARGUMENTS` / `{{args}}` (index 0 = all) or `$1`..`$9`. In text, the value. In a shell span,
    // never the value: a reference to positional parameter index+1, which the span's
    // `set -- …` prefix binds, so argument text is data in every quoting context.
    std::string get(std::size_t index, Where where) {
        used_ = true;
        if (where == Where::text) {
            return index == 0                  ? std::string(all_)
                   : index - 1 < parts_.size() ? parts_[index - 1]
                                               : std::string{};
        }
        const auto ref = std::format("${{{}}}", index + 1);
        switch (where) {
        case Where::shell_double:
            return ref; // expanded once inside "…", never re-parsed
        case Where::shell_single:
            return std::format("'\"{}\"'", ref); // leave the '…', expand quoted, reopen it
        default:
            return std::format("\"{}\"", ref);
        }
    }

    // `set -- 'all' 'arg1' … 'arg9'; `: the values a shell span's references read.
    [[nodiscard]] std::string positional_prefix() const {
        std::string out = "set -- " + shell_quote(all_);
        for (std::size_t i = 0; i < 9; ++i) {
            out += ' ';
            out += shell_quote(i < parts_.size() ? std::string_view(parts_[i]) : "");
        }
        return out + "; ";
    }

    [[nodiscard]] bool used() const { return used_; }

    // Every non-empty argument value, the whole string first: what a failure must not quote.
    [[nodiscard]] std::vector<std::string> values() const {
        std::vector<std::string> out;
        if (!all_.empty()) {
            out.emplace_back(all_);
        }
        for (const auto& p : parts_) {
            if (!p.empty()) {
                out.push_back(p);
            }
        }
        return out;
    }

private:
    std::string_view all_;
    std::vector<std::string> parts_;
    bool used_ = false;
};

// Fills placeholders in one left-to-right pass over template text (never over a substitution).
// In a shell span (`shell`) it tracks the quoting the template is in, so each reference fits
// its context; `used` says whether any placeholder was filled. Inside a command substitution
// (`$(…)`, `` `…` ``) or a parameter expansion (`${…}`) quoting starts over, which this does not
// model: a placeholder there is an error, never a guess.
std::expected<std::string, std::string>
fill(std::string_view text, Args& args, bool gemini, bool shell, bool& used) {
    std::string out;
    Where where = shell ? Where::shell : Where::text;
    int nested = 0; // open $( ${ ` and the parentheses inside them
    bool in_backtick = false;
    std::size_t i = 0;
    while (i < text.size()) {
        std::optional<std::size_t> index;
        std::size_t width = 0;
        if (gemini && text.substr(i).starts_with("{{args}}")) {
            index = 0;
            width = 8;
        } else if (!gemini && text.substr(i).starts_with("$ARGUMENTS")) {
            index = 0;
            width = 10;
        } else if (!gemini && text[i] == '$' && i + 1 < text.size() && text[i + 1] >= '1' &&
                   text[i + 1] <= '9') {
            index = static_cast<std::size_t>(text[i + 1] - '0');
            width = 2;
        }
        if (index) {
            if (nested > 0 || in_backtick) {
                return std::unexpected(std::format(
                    "a placeholder inside $(…), ${{…}} or `…` in a shell span is not supported: "
                    "bind it to a variable first, e.g. `a=$1; printf '%s' \"$(cmd \"$a\")\"` "
                    "(at: {})",
                    text.substr(i, width)));
            }
            out += args.get(*index, where);
            used = true;
            i += width;
            continue;
        }
        const char c = text[i];
        if (shell) {
            if (c == '\\' && where != Where::shell_single && i + 1 < text.size()) {
                out += text.substr(i, 2); // an escaped character changes no quoting
                i += 2;
                continue;
            }
            if (where != Where::shell_single) {
                if (c == '$' && i + 1 < text.size() && (text[i + 1] == '(' || text[i + 1] == '{')) {
                    ++nested;
                    out += text.substr(i, 2);
                    i += 2;
                    continue;
                }
                if (nested > 0 && c == '(') {
                    ++nested;
                } else if (nested > 0 && (c == ')' || c == '}')) {
                    --nested;
                } else if (c == '`') {
                    in_backtick = !in_backtick;
                }
            }
            if (c == '\'' && where != Where::shell_double) {
                where = where == Where::shell_single ? Where::shell : Where::shell_single;
            } else if (c == '"' && where != Where::shell_single) {
                where = where == Where::shell_double ? Where::shell : Where::shell_double;
            }
        }
        out += c;
        ++i;
    }
    return out;
}

// The `}` closing a `{` opened just before `from`, skipping balanced inner braces (`{{args}}`)
// and anything quoted or escaped as the shell reads it (`!{printf '%s' '}'}`).
std::size_t closing_brace(std::string_view text, std::size_t from) {
    int depth = 0;
    char quote = 0;
    for (auto i = from; i < text.size(); ++i) {
        const char c = text[i];
        if (quote == '\'') {
            if (c == '\'') {
                quote = 0;
            }
            continue;
        }
        if (c == '\\') {
            ++i; // an escaped character, inside "…" or outside quotes
            continue;
        }
        if (quote == '"') {
            if (c == '"') {
                quote = 0;
            }
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}') {
            if (depth == 0) {
                return i;
            }
            --depth;
        }
    }
    return std::string_view::npos;
}

// Markdown: `` !`cmd` `` and `@path` (at a word start; whether the file exists is decided when
// that segment is expanded, after the spans before it ran). Gemini: `!{cmd}` and `@{path}`
// (must exist).
std::expected<std::vector<Segment>, std::string>
parse_template(std::string_view tmpl, Args& args, bool gemini) {
    std::vector<Segment> out;
    std::string literal;
    std::string error;
    auto flush = [&] {
        if (!literal.empty()) {
            bool used = false;
            auto text = fill(literal, args, gemini, false, used);
            if (text) {
                out.push_back({Segment::Kind::text, std::move(*text)});
            } else {
                error = text.error();
            }
            literal.clear();
        }
    };
    const std::string_view shell_open = gemini ? "!{" : "!`";
    const char shell_close = gemini ? '}' : '`';
    std::size_t i = 0;
    while (i < tmpl.size()) {
        if (tmpl.substr(i).starts_with(shell_open)) {
            auto end = gemini ? closing_brace(tmpl, i + 2) : tmpl.find(shell_close, i + 2);
            if (end != std::string_view::npos) {
                flush();
                bool used = false;
                const auto source = tmpl.substr(i + 2, end - i - 2);
                auto cmd = fill(source, args, gemini, true, used);
                if (!cmd) {
                    return std::unexpected(cmd.error());
                }
                out.push_back({Segment::Kind::shell,
                               used ? args.positional_prefix() + *cmd : *cmd,
                               std::string(source)});
                i = end + 1;
                continue;
            }
        }
        if (gemini && tmpl.substr(i).starts_with("@{")) {
            auto end = tmpl.find('}', i + 2);
            if (end != std::string_view::npos) {
                flush();
                out.push_back(
                    {Segment::Kind::file, std::string(trim(tmpl.substr(i + 2, end - i - 2)))});
                i = end + 1;
                continue;
            }
        }
        if (!gemini && tmpl[i] == '@') {
            const bool word_start =
                i == 0 || tmpl[i - 1] == ' ' || tmpl[i - 1] == '\n' || tmpl[i - 1] == '\t';
            auto end = i + 1;
            while (end < tmpl.size() && path_char(tmpl[end])) {
                ++end;
            }
            auto rel = tmpl.substr(i + 1, end - i - 1);
            while (rel.ends_with('.')) {
                rel.remove_suffix(1);
                --end;
            }
            if (word_start && !rel.empty()) {
                flush();
                out.push_back({Segment::Kind::file, std::string(rel), {}, true});
                i = end;
                continue;
            }
        }
        literal += tmpl[i];
        ++i;
    }
    flush();
    if (!error.empty()) {
        return std::unexpected(error);
    }
    return out;
}

} // namespace

boost::asio::awaitable<std::expected<std::string, std::string>>
expand_command(const imports::CommandDef& def, std::string_view args, Shell& shell, fs::path root) {
    const bool gemini = def.syntax == imports::CommandDef::Syntax::gemini_toml;
    Args bound(args);
    const auto segments = parse_template(def.body, bound, gemini);
    if (!segments) {
        co_return std::unexpected(std::format("{}: {}", def.name, segments.error()));
    }
    std::string out;
    std::size_t include_budget = kIncludeTotalCap;
    for (const auto& seg : *segments) {
        switch (seg.kind) {
        case Segment::Kind::text:
            out += seg.value;
            break;
        case Segment::Kind::shell: {
            auto ran =
                co_await shell_span(def.name, shell, root, seg.value, seg.source, bound.values());
            if (!ran) {
                co_return std::unexpected(ran.error());
            }
            out += *ran;
            break;
        }
        case Segment::Kind::file: {
            auto block = file_block(root, seg.value, include_budget, seg.optional);
            if (!block) {
                co_return std::unexpected(block.error());
            }
            out += *block;
            break;
        }
        }
    }
    if (!bound.used() && !args.empty()) {
        out += gemini ? std::format("\n\n{}", args) : std::format("\n\nARGUMENTS: {}", args);
    }
    co_return out;
}

std::string run_rules(const prompt::Library& library) {
    const auto text = library.get(kGoalPrompt).value_or("");
    const auto request = section(text, "Request");
    if (request.empty()) {
        return std::string(trim(text));
    }
    const auto from = static_cast<std::size_t>(request.data() - text.data());
    return std::format(
        "{}\n\n{}", trim(text.substr(0, from)), trim(text.substr(from + request.size())));
}

std::string without_prompts(std::string message, const prompt::Library& library) {
    constexpr std::string_view kArgs = "{{args}}";
    constexpr auto npos = std::string_view::npos;
    if (const auto rules = run_rules(library); !rules.empty()) {
        if (const auto at = message.find(rules); at != npos) {
            message.erase(at, rules.size());
        }
    }
    for (const auto name : kRunCommands) {
        const auto tmpl = library.get(std::format("prompts/commands/{}.md", name)).value_or("");
        const auto args = tmpl.find(kArgs);
        if (args == npos) {
            continue;
        }
        const auto before = tmpl.substr(0, args);
        const auto at = message.find(before);
        if (at == npos) {
            continue;
        }
        // Below the request other places are filled in, each run its own way: it is known by what
        // stands before the first and after the last of them.
        const auto after = trim(tmpl.substr(args + kArgs.size()));
        const auto first = after.substr(0, after.find("{{"));
        const auto last = after.substr(after.contains("}}") ? after.rfind("}}") + 2 : 0);
        const auto from = message.find(first, at + before.size());
        const auto to = from == npos ? npos : message.find(last, from);
        if (to != npos) {
            const auto words = trim(std::string_view(message).substr(0, from)).size();
            message.erase(words, to + last.size() - words);
        }
        message.replace(at, before.size(), std::format("/{} ", name));
    }
    return message;
}

boost::asio::awaitable<std::expected<Prepared, std::string>>
prepare(const Invocation& inv,
        const prompt::Library& library,
        const imports::CommandCatalog& catalog,
        Shell& shell,
        fs::path root,
        std::string_view scratch_dir,
        std::string_view scratchpad,
        const tools::SkillSource* skills) {
    using K = Invocation::Kind;
    Prepared p;
    switch (inv.kind) {
    case K::plain:
        if (inv.args.empty()) {
            co_return std::unexpected("nothing to do: the line is empty");
        }
        if (auto prompt = attach_files(inv.args, root)) {
            p.prompt = std::move(*prompt);
        } else {
            co_return std::unexpected(prompt.error());
        }
        p.goal = inv.args;
        co_return p;
    case K::goal:
    case K::feature:
    case K::planx:
        if (inv.args.empty()) { // the plan the session wrote is `args` by now
            co_return std::unexpected(std::format("nothing to do: type a goal{}",
                                                  inv.kind == K::feature
                                                      ? " (alone it builds the plan this session "
                                                        "wrote, and this session wrote no plan)"
                                                      : ""));
        }
        [[fallthrough]];
    case K::init: {
        p.goal = inv.args.empty() ? std::string("/") + inv.name : inv.args;
        p.run = true;
        p.judged = inv.kind == K::goal || inv.kind == K::feature;
        auto tmpl = library.get(std::format("prompts/commands/{}.md", inv.name));
        if (!tmpl) {
            co_return std::unexpected(
                std::format("prompts/commands/{}.md is not embedded", inv.name));
        }
        const auto args = attach_files(inv.args, root);
        if (!args) {
            co_return std::unexpected(args.error());
        }
        std::array vars{prompt::Var{"args", *args},
                        prompt::Var{"scratch_dir", scratch_dir},
                        prompt::Var{"scratchpad", scratchpad}};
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
        // `l` for local: the repo's own version of one of lol's run commands.
        if (inv.name.starts_with('l') &&
            std::ranges::contains(kRunCommands, std::string_view(inv.name).substr(1))) {
            p.run = true;
            p.prompt += kFooter;
            p.prompt += trim(section(library.get(kGoalPrompt).value_or(""), "The report"));
            p.judged = inv.name == "lfeature" || inv.name == "lgoal";
            if (p.judged) {
                p.prompt += kJudgedFooter;
            }
        }
        co_return p;
    }
    case K::skill: {
        const auto body = skills == nullptr ? std::nullopt : skills->find(inv.name);
        if (!body) {
            co_return std::unexpected(std::format("/{}: the skill cannot be read", inv.name));
        }
        // Not expand_command(): a skill is prose, where `!x` and `@types/node` are just text.
        p.prompt = std::string(trim(parse_frontmatter(body->text).body));
        replace_each(p.prompt, "{{scratch_dir}}", scratch_dir);
        replace_each(p.prompt, "{{scratchpad}}", scratchpad);
        if (p.prompt.contains("$ARGUMENTS")) {
            replace_each(p.prompt, "$ARGUMENTS", inv.args);
        } else if (!inv.args.empty()) {
            p.prompt += "\n\nThe user's words for this run:\n" + inv.args;
        }
        if (!body->dir.empty()) {
            p.prompt = std::format("[skill {}: relative paths resolve against {}]\n\n{}",
                                   inv.name,
                                   body->dir.string(),
                                   p.prompt);
        }
        p.goal = std::string(trim(std::format("/{} {}", inv.name, inv.args)));
        co_return p;
    }
    case K::housekeeping:
        co_return std::unexpected(
            std::format("/{} is answered by the REPL: start lol without -p", inv.name));
    case K::unknown:
        break;
    }
    co_return std::unexpected(std::format("/{}: no such command", inv.name));
}

} // namespace lol::agent
