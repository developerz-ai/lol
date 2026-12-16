// edit (contracts § 3): edits[] of old → new, matched against the ORIGINAL file, non-overlapping,
// all or nothing. Exact first, then the looser rungs of the ladder; line endings, BOM and the
// trailing newline kept; a miss returns the nearest numbered lines or "already applied".

#include "lol/tools/builtin.hpp"
#include "lol/tools/edit_match.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/undo.hpp"

#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace lol::tools {

namespace {

struct Planned {
    std::size_t edit = 0; // 1-based index in edits[]
    edit::Span span;      // in the normalised text
    // One copy per edit, shared by all its spans: all:true over many matches must not copy the
    // replacement once per match.
    std::shared_ptr<const std::string> replacement;
};

constexpr std::size_t kShownLocations = 10;

// "3, 7, 19 and 41 more": line numbers of the first spans, in one forward scan.
std::string locations(std::string_view text, const std::vector<edit::Span>& spans) {
    std::string out;
    std::size_t line = 1;
    std::size_t at = 0;
    for (std::size_t i = 0; i < spans.size() && i < kShownLocations; ++i) {
        line += static_cast<std::size_t>(
            std::count(text.begin() + static_cast<std::ptrdiff_t>(at),
                       text.begin() + static_cast<std::ptrdiff_t>(spans[i].begin),
                       '\n'));
        at = spans[i].begin;
        out += std::format("{}{}", out.empty() ? "" : ", ", line);
    }
    if (spans.size() > kShownLocations) {
        out += std::format(" and {} more", spans.size() - kShownLocations);
    }
    return out;
}

struct Spec {
    std::string old;
    std::string replacement;
    bool all = false;
};

std::expected<std::vector<Spec>, std::string> specs_of(const Args& args) {
    std::vector<Spec> out;
    for (const auto& e : args.at("edits").as_array()) {
        const auto& o = e.as_object();
        Spec s{.old = std::string(o.at("old").as_string()),
               .replacement = std::string(o.at("new").as_string()),
               .all = o.contains("all") && o.at("all").as_bool()};
        // Match on LF text: a CRLF `old` from the model would never match the normalised file.
        s.old = edit::with_endings(s.old, false);
        s.replacement = edit::with_endings(s.replacement, false);
        out.push_back(std::move(s));
    }
    if (out.empty()) {
        return std::unexpected(std::string("edits is empty"));
    }
    return out;
}

std::expected<std::vector<Planned>, std::string> plan(std::string_view text,
                                                      std::span<const Spec> specs,
                                                      bool never_read,
                                                      std::vector<std::string>& notes) {
    std::vector<Planned> planned;
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const auto& s = specs[i];
        const auto n = i + 1;
        if (s.old.empty()) {
            return std::unexpected(
                std::format("edit {}: old is empty; use write to create a file", n));
        }
        if (s.old == s.replacement) {
            return std::unexpected(std::format("edit {}: old and new are identical", n));
        }
        auto old = s.old;
        auto replacement = s.replacement;
        auto match = edit::find(text, old);
        if (!match) {
            // Some models send XML-escaped arguments (&lt; &#10;): retry unescaped.
            if (auto unescaped = edit::xml_unescape(old)) {
                if (auto m = edit::find(text, *unescaped)) {
                    match = std::move(m);
                    old = std::move(*unescaped);
                    replacement = edit::xml_unescape(replacement).value_or(replacement);
                    notes.push_back(std::format("edit {}: matched after XML-unescaping", n));
                }
            }
        }
        if (!match) {
            return std::unexpected(
                std::format("edit {}: {}", n, edit::miss_hint(text, old, replacement)));
        }
        if (match->spans.size() > 1 && !s.all) {
            return std::unexpected(std::format("edit {}: old matches {} places (lines {}); add "
                                               "surrounding lines to make it unique, "
                                               "or set all:true",
                                               n,
                                               match->spans.size(),
                                               locations(text, match->spans)));
        }
        // The matcher skips past each exact hit, so `ana` in `banana` reports one span; a second
        // occurrence overlapping it still makes `old` ambiguous.
        // The same holds on a looser rung: search again just past the first hit, at any rung no
        // looser than the one that matched.
        if (match->spans.size() == 1 && !s.all) {
            const auto first = match->spans.front().begin;
            std::optional<std::size_t> again;
            if (match->rung == edit::Rung::exact) {
                if (const auto at = text.find(old, first + 1); at != std::string_view::npos) {
                    again = at;
                }
            } else {
                // whole-line rungs match from a line start: the next one after the first hit
                const auto nl = text.find('\n', first);
                const auto from = match->rung == edit::Rung::typographic ? first + 1
                                  : nl == std::string_view::npos         ? text.size()
                                                                         : nl + 1;
                if (auto m = edit::find(text.substr(from), old); m && m->rung <= match->rung) {
                    again = from + m->spans.front().begin;
                }
            }
            if (again) {
                return std::unexpected(std::format(
                    "edit {}: old matches overlapping places (lines {}, {}); add surrounding "
                    "lines to make it unique",
                    n,
                    edit::line_of(text, first),
                    edit::line_of(text, *again)));
            }
        }
        if (never_read && (match->rung != edit::Rung::exact || match->spans.size() > 1)) {
            return std::unexpected(std::format("edit {}: only a unique exact match may edit a file "
                                               "you have not read; read it first",
                                               n));
        }
        if (match->rung != edit::Rung::exact) {
            notes.push_back(std::format(
                "edit {} matched {}; check the result", n, edit::to_string(match->rung)));
        }
        const auto shared = std::make_shared<const std::string>(std::move(replacement));
        for (const auto& sp : match->spans) {
            planned.push_back({.edit = n, .span = sp, .replacement = shared});
        }
    }
    std::ranges::sort(planned, {}, [](const Planned& p) { return p.span.begin; });
    for (std::size_t i = 1; i < planned.size(); ++i) {
        if (planned[i].span.begin < planned[i - 1].span.end) {
            return std::unexpected(
                std::format("edits {} and {} overlap (line {}); merge them into one edit",
                            planned[i - 1].edit,
                            planned[i].edit,
                            edit::line_of(text, planned[i].span.begin)));
        }
    }
    return planned;
}

boost::asio::awaitable<ToolResult> run_edit(const Args& args, Ctx& ctx) {
    const auto path = ctx.resolve(args.at("path").as_string());
    if (auto refused = edit::refuse_path(path)) {
        co_return fail(std::move(*refused));
    }
    if (ctx.may_write) {
        for (const auto& target : edit::write_targets(path)) {
            if (auto allowed = ctx.may_write(target); !allowed) {
                co_return fail(allowed.error());
            }
        }
    }
    auto specs = specs_of(args);
    if (!specs) {
        co_return fail(specs.error());
    }
    const auto guard = ctx.services.locks.lock(path);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        co_return fail(
            std::filesystem::exists(path, ec)
                ? std::format("{} is not a regular file", path.string())
                : std::format("{} does not exist; use write to create it", path.string()));
    }
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        co_return fail(std::format("{}: {}", path.string(), ec.message()));
    }
    if (size > kMaxEditableBytes) {
        co_return fail(std::format("{} is {} bytes; edit refuses files over {} bytes",
                                   path.string(),
                                   size,
                                   kMaxEditableBytes));
    }
    auto raw = read_file(path, kMaxEditableBytes);
    if (!raw) {
        co_return fail(raw.error());
    }
    if (looks_binary(*raw)) {
        co_return fail(std::format("{} is binary; edit works on text files", path.string()));
    }
    const bool never_read = !ctx.agent.files.seen(path);
    if (!never_read) {
        // Judged on the bytes the edit is planned on, not on a second read that could differ.
        if (auto fresh = ctx.agent.files.check_fresh(path, *raw); !fresh) {
            co_return fail(fresh.error());
        }
    }
    const edit::Normalized norm(*raw);
    std::vector<std::string> notes;
    auto planned = plan(norm.text(), *specs, never_read, notes);
    if (!planned) {
        co_return fail(std::format("{}: {}", path.string(), planned.error()));
    }

    const bool crlf = norm.conventions().crlf;
    // Exact: the raw bytes each span removes and the bytes its encoded replacement adds.
    std::size_t projected = raw->size();
    for (const auto& p : *planned) {
        projected -= norm.raw_offset(p.span.end) - norm.raw_offset(p.span.begin);
        projected += edit::with_endings(*p.replacement, crlf).size();
    }
    if (projected > kMaxEditableBytes) {
        co_return fail(std::format("{}: the edit would make the file about {} bytes; edit refuses "
                                   "results over {} bytes (use bash for generated content)",
                                   path.string(),
                                   projected,
                                   kMaxEditableBytes));
    }
    std::string out;
    out.reserve(projected);
    std::size_t raw_pos = 0;
    std::size_t added = 0;
    std::size_t removed = 0;
    for (const auto& p : *planned) {
        const auto begin = norm.raw_offset(p.span.begin);
        const auto end = norm.raw_offset(p.span.end);
        out.append(*raw, raw_pos, begin - raw_pos);
        out += edit::with_endings(*p.replacement, crlf);
        raw_pos = end;
        removed += edit::count_lines(norm.text().substr(p.span.begin, p.span.end - p.span.begin));
        added += edit::count_lines(*p.replacement);
    }
    out.append(*raw, raw_pos);
    const UndoNote undo(ctx, path, *raw);
    if (auto w = write_atomic(path, out); !w) {
        co_return fail(w.error());
    }
    if (auto note = undo.written(out); !note.empty()) {
        notes.push_back(std::move(note));
    }
    ctx.agent.files.record(path, out, FileOp::write);
    std::string text = std::format("ok: {} edits, +{} −{}", planned->size(), added, removed);
    for (const auto& n : notes) {
        text += "\n" + n;
    }
    co_return ok(std::move(text));
}

} // namespace

Tool edit_tool() {
    return Tool{
        .name = "edit",
        .description =
            "Replace text in an existing file: edits[] of {old, new, all?}, each matched against "
            "the file as it was before this call, all applied or none. `old` must match exactly "
            "and once (copy it from read output without the `N: ` prefix; include enough lines to "
            "be unique), or set all:true to replace every match. Whitespace and typographic "
            "quote differences are tolerated as a fallback. Line endings and BOM are kept. A miss "
            "returns the closest lines or says the edit is already applied. Use write for new "
            "files.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "path": {"type": "string", "description": "file to edit, absolute or relative to the cwd"},
                "edits": {
                    "type": "array",
                    "minItems": 1,
                    "description": "replacements, matched against the original file, non-overlapping",
                    "items": {
                        "type": "object",
                        "properties": {
                            "old": {"type": "string", "description": "exact text to replace"},
                            "new": {"type": "string", "description": "replacement text"},
                            "all": {"type": "boolean", "description": "replace every match (default false)"}
                        },
                        "required": ["old", "new"]
                    }
                }
            },
            "required": ["path", "edits"]
        })json"),
        .run = run_edit,
    };
}

} // namespace lol::tools
