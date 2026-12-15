// grep (contracts § 3): `rg --json` when rg is on PATH, else Boost.Regex over the same walk rules.
// Both engines yield GrepFindings and share one renderer, so the model sees one format.

#include "lol/simd/simd.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/walk.hpp"

#include <boost/json/parse.hpp>
#include <boost/regex.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <map>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace lol::tools {

namespace search {

namespace {

constexpr std::size_t kMaxFileBytes = 5UZ * 1024 * 1024;
constexpr std::size_t kMaxLineChars = 500;

std::string clip(std::string_view line) {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.remove_suffix(1);
    }
    if (line.size() <= kMaxLineChars) {
        return std::string(line);
    }
    return std::string(line.substr(0, kMaxLineChars)) + " …[line cut]";
}

std::string base64_decode(std::string_view in) {
    static constexpr std::string_view kAlpha =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    unsigned int buf = 0;
    int bits = 0;
    for (const char c : in) {
        const auto v = kAlpha.find(c);
        if (v == std::string_view::npos) {
            continue; // '=' padding and whitespace
        }
        buf = (buf << 6U) | static_cast<unsigned int>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buf >> static_cast<unsigned int>(bits)) & 0xffU));
        }
    }
    return out;
}

// rg's {"text": …} or, for bytes that are not UTF-8, {"bytes": base64}.
std::string text_of(const boost::json::value* v) {
    if (v == nullptr || !v->is_object()) {
        return {};
    }
    const auto& o = v->get_object();
    if (const auto* t = o.if_contains("text"); t != nullptr && t->is_string()) {
        return std::string(t->get_string());
    }
    if (const auto* b = o.if_contains("bytes"); b != nullptr && b->is_string()) {
        return base64_decode(b->get_string());
    }
    return {};
}

// rg --glob semantics: positives whitelist, `!` negatives exclude; no '/' → basename at any depth.
class GlobFilter {
public:
    explicit GlobFilter(std::string_view glob) {
        if (glob.empty()) {
            return;
        }
        const bool negate = glob.starts_with('!');
        if (negate) {
            glob.remove_prefix(1);
        }
        // An over-budget glob is refused before a filter is built (grep_fallback, run_grep).
        for (auto& g : expand_braces(glob).value_or(std::vector<std::string>{})) {
            (negate ? negatives_ : positives_).push_back(std::move(g));
        }
    }

    [[nodiscard]] bool keep(std::string_view rel) const {
        const auto slash = rel.rfind('/');
        const auto base = slash == std::string_view::npos ? rel : rel.substr(slash + 1);
        auto hit = [&](const std::string& g) {
            if (g.starts_with('/')) {
                return wildmatch(std::string_view(g).substr(1), rel); // anchored at the root
            }
            return wildmatch(g, g.find('/') == std::string::npos ? base : rel);
        };
        if (std::ranges::any_of(negatives_, hit)) {
            return false;
        }
        return positives_.empty() || std::ranges::any_of(positives_, hit);
    }

private:
    std::vector<std::string> positives_;
    std::vector<std::string> negatives_;
};

// Match lines of one file plus `context` lines around each, merged. At most `budget` match lines
// are kept (budget is decremented); every further match is only counted in `omitted`.
void search_text(std::string_view text,
                 const boost::regex& re,
                 int context,
                 FileHits& out,
                 std::size_t& budget,
                 std::size_t& omitted) {
    std::vector<std::string_view> lines;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        lines.push_back(text.substr(0, nl));
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
    }
    std::vector<std::size_t> hits;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (boost::regex_search(lines[i].begin(), lines[i].end(), re)) {
            if (hits.size() < budget) {
                hits.push_back(i);
            } else {
                ++omitted;
            }
        }
    }
    budget -= hits.size();
    const auto ctx = static_cast<std::size_t>(std::max(context, 0));
    std::size_t next = 0; // first line index not yet emitted
    for (std::size_t h = 0; h < hits.size(); ++h) {
        const auto from = std::max(next, hits[h] >= ctx ? hits[h] - ctx : 0);
        const auto to = std::min(lines.size() - 1, hits[h] + ctx);
        for (auto i = from; i <= to; ++i) {
            const bool match = std::ranges::binary_search(hits, i);
            out.lines.push_back(HitLine{.number = i + 1, .text = clip(lines[i]), .match = match});
        }
        next = to + 1;
    }
}

} // namespace

std::expected<GrepFindings, std::string> grep_fallback(const GrepQuery& q) {
    if (auto guard = check_regex(q.pattern); !guard) {
        return std::unexpected(guard.error());
    }
    if (auto globs = expand_braces(q.glob); !globs) {
        return std::unexpected(globs.error());
    }
    const auto flags =
        static_cast<boost::regex::flag_type>(boost::regex::perl | boost::regex::no_except |
                                             (q.case_insensitive ? boost::regex::icase : 0));
    const boost::regex re(q.pattern, flags);
    if (re.status() != 0) {
        return std::unexpected(std::format("invalid regex `{}`", q.pattern));
    }
    GrepFindings out;
    out.context = q.context > 0;
    out.context_lines = q.context;
    std::size_t unreadable = 0;
    std::size_t skipped_big = 0;
    bool too_complex = false;
    const GlobFilter filter(q.glob);
    // No regex syntax and case-sensitive: the pattern is a literal, and most files lack it.
    const bool literal =
        !q.case_insensitive && q.pattern.find_first_of("\\^$.|?*+()[]{}") == std::string::npos;
    auto budget = q.max == 0 ? std::numeric_limits<std::size_t>::max() : q.max;
    // An explicitly named file is searched whatever the glob says (as rg does).
    auto search_file = [&](const std::filesystem::path& abs, std::string_view rel, bool named) {
        if (!named && !filter.keep(rel)) {
            return true;
        }
        // Plain reads, never a mapping: a file truncated by another process mid-search must give
        // short data, not SIGBUS.
        std::error_code size_ec;
        if (const auto size = std::filesystem::file_size(abs, size_ec);
            !size_ec && size > kMaxFileBytes) {
            ++skipped_big;
            return true;
        }
        auto read = read_file_upto(abs, kMaxFileBytes);
        if (!read) {
            ++unreadable;
            return true;
        }
        if (!*read) {
            ++skipped_big; // grew past the cap after the stat: the read stopped there
            return true;
        }
        const auto& content = *read;
        if (looks_binary(*content)) {
            return true;
        }
        if (literal && simd::find_literal(*content, q.pattern) == simd::kNpos) {
            return true; // a literal absent from the file is absent from every line of it
        }
        FileHits hits{.path = display_path(abs, q.cwd), .lines = {}};
        try {
            search_text(*content, re, q.context, hits, budget, out.omitted);
        } catch (const std::runtime_error&) {
            too_complex = true; // Boost.Regex's own backtracking limit tripped: say so, stop
            return false;
        }
        if (!hits.lines.empty()) {
            out.files.push_back(std::move(hits));
        }
        return true;
    };
    std::error_code ec;
    if (std::filesystem::is_regular_file(q.root, ec)) {
        (void)search_file(q.root, q.root.filename().string(), true);
    } else {
        const auto stats =
            walk(WalkOptions{.root = q.root, .skip = {q.scratch}, .gitignore = true},
                 [&](const WalkEntry& e) { return search_file(e.path, e.rel, false); });
        unreadable += stats.unreadable_dirs;
    }
    if (too_complex) {
        return std::unexpected(std::format(
            "pattern `{}` is too complex for the regex fallback (backtracking limit); simplify it "
            "or install ripgrep (rg)",
            q.pattern));
    }
    if (unreadable > 0) {
        out.notes.push_back(std::format("{} paths could not be read", unreadable));
    }
    if (skipped_big > 0) {
        out.notes.push_back(std::format("{} files over 5 MiB skipped", skipped_big));
    }
    return out;
}

GrepFindings parse_rg_json(std::string_view json_lines) {
    std::map<std::string, FileHits> by_path;
    while (!json_lines.empty()) {
        const auto nl = json_lines.find('\n');
        const auto line = json_lines.substr(0, nl);
        json_lines = nl == std::string_view::npos ? std::string_view{} : json_lines.substr(nl + 1);
        boost::system::error_code ec;
        const auto v = boost::json::parse(line, ec);
        if (ec || !v.is_object()) {
            continue; // a cut final line when the output cap was hit
        }
        const auto& o = v.get_object();
        const auto* type = o.if_contains("type");
        const auto* data = o.if_contains("data");
        if (type == nullptr || !type->is_string() || data == nullptr || !data->is_object()) {
            continue;
        }
        const std::string_view t = type->get_string();
        if (t != "match" && t != "context") {
            continue;
        }
        const auto& d = data->get_object();
        std::string path = text_of(d.if_contains("path"));
        if (path.starts_with("./")) {
            path.erase(0, 2);
        }
        std::string text = text_of(d.if_contains("lines"));
        const auto* num = d.if_contains("line_number");
        if (path.empty() || num == nullptr || !num->is_number()) {
            continue;
        }
        auto& fh = by_path[path];
        fh.path = path;
        fh.lines.push_back(HitLine{
            .number = num->to_number<std::uint64_t>(), .text = clip(text), .match = t == "match"});
    }
    GrepFindings out;
    for (auto& [p, fh] : by_path) {
        out.files.push_back(std::move(fh));
    }
    return out;
}

std::string render_grep(GrepFindings findings, std::size_t max) {
    std::ranges::sort(findings.files, {}, &FileHits::path);
    std::size_t total = 0;
    for (auto& f : findings.files) {
        std::ranges::sort(f.lines, {}, &HitLine::number);
        total += static_cast<std::size_t>(std::ranges::count_if(f.lines, &HitLine::match));
    }
    total += findings.omitted;
    std::string out;
    std::size_t shown = 0;
    for (const auto& f : findings.files) {
        if (shown >= max) {
            break;
        }
        std::uint64_t prev = 0;
        std::uint64_t last_kept = 0;
        for (const auto& line : f.lines) {
            // Past the cap: no more matches, but the context after the last kept one stays, a hit
            // inside that window included (shown as context, not counted).
            const bool past = shown >= max;
            if (past && (last_kept == 0 || line.number > last_kept + static_cast<std::uint64_t>(
                                                                         findings.context_lines))) {
                break;
            }
            const bool as_match = line.match && !past;
            if (findings.context && prev != 0 && line.number > prev + 1) {
                out += "--\n";
            }
            out += std::format("{}{}{}{}{}\n",
                               f.path,
                               as_match ? ':' : '-',
                               line.number,
                               as_match ? ':' : '-',
                               line.text);
            prev = line.number;
            if (as_match) {
                ++shown;
                last_kept = line.number;
            }
        }
    }
    if (total == 0) {
        out = "no matches\n";
    } else if (total > shown) {
        out += std::format("{} more matches; narrow the pattern or raise max\n", total - shown);
    }
    for (const auto& n : findings.notes) {
        out += std::format("[{}]\n", n);
    }
    out.pop_back();
    return out;
}

} // namespace search

namespace {

namespace asio = boost::asio;

constexpr std::size_t kRgOutputCap = 16UZ * 1024 * 1024;
constexpr std::chrono::milliseconds kRgDeadline{60'000};
constexpr std::int64_t kDefaultMax = 200;
constexpr std::int64_t kMaxContext = 20;

asio::awaitable<std::expected<search::GrepFindings, std::string>>
grep_rg(const search::GrepQuery& q, const std::filesystem::path& rg, const Ctx& ctx) {
    std::vector<std::string> argv{rg.string(),
                                  "--json",
                                  "--no-config",
                                  "--hidden",
                                  "--no-require-git",
                                  "--max-filesize",
                                  "5M",
                                  "--glob",
                                  "!.git"};
    for (const auto* name : {"node_modules",
                             ".venv",
                             "target",
                             "dist",
                             "build",
                             ".next",
                             "coverage",
                             "__pycache__",
                             ".ssh",
                             ".aws",
                             ".gnupg",
                             ".kube",
                             ".docker"}) {
        argv.emplace_back("--glob");
        argv.push_back(std::format("!{}/", name));
    }
    if (!q.scratch.empty()) {
        const auto rel = q.scratch.lexically_relative(q.root).generic_string();
        if (!rel.empty() && !rel.starts_with("..")) {
            argv.emplace_back("--glob");
            argv.push_back(std::format("!/{}/", rel));
        }
    }
    if (q.case_insensitive) {
        argv.emplace_back("-i");
    }
    if (q.context > 0) {
        argv.emplace_back("-C");
        argv.push_back(std::to_string(q.context));
    }
    // A positive rg --glob overrides .gitignore (it whitelists ignored files), so only an
    // exclusion goes to rg; a positive glob filters rg's results below, like the fallback.
    const bool positive_glob = !q.glob.empty() && !q.glob.starts_with('!');
    if (!q.glob.empty() && !positive_glob) {
        argv.emplace_back("--glob");
        argv.push_back(q.glob);
    }
    argv.emplace_back("-e");
    argv.push_back(q.pattern);
    argv.emplace_back("--");
    auto target = q.root == q.cwd ? std::string(".") : search::display_path(q.root, q.cwd);
    if (target.starts_with('-')) {
        target.insert(0, "./"); // rg reads stdin for `-`, even after `--`
    }
    argv.push_back(target);
    SpawnSpec spec{.argv = std::move(argv),
                   .cwd = q.cwd,
                   .env = child_environment({.strip = ctx.services.secret_env, .set = {}}),
                   .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}};
    auto run = co_await run_command(std::move(spec), kRgOutputCap, kRgDeadline);
    if (!run) {
        co_return std::unexpected(
            std::format("grep: {}; narrow the path or the pattern", run.error()));
    }
    if (positive_glob && run->truncated) {
        // The glob filters rg's output after the fact, so other files may have filled the cap:
        // the in-process search applies the glob before it reads a file.
        co_return search::grep_fallback(q);
    }
    auto findings = search::parse_rg_json(run->out);
    findings.context = q.context > 0;
    findings.context_lines = q.context;
    if (positive_glob) {
        const search::GlobFilter keep(q.glob);
        std::error_code kind_ec;
        const bool one_file = std::filesystem::is_regular_file(q.root, kind_ec);
        std::erase_if(findings.files, [&](const search::FileHits& f) {
            const auto rel =
                (q.cwd / f.path).lexically_normal().lexically_relative(q.root).generic_string();
            return !one_file && !keep.keep(rel); // a named file is searched whatever the glob
        });
    }
    if (run->exit_code >= 2) {
        auto err = run->err;
        while (!err.empty() && (err.back() == '\n' || err.back() == ' ')) {
            err.pop_back();
        }
        if (findings.files.empty()) {
            co_return std::unexpected(std::format("rg failed: {}", err));
        }
        findings.notes.push_back(
            std::format("rg reported errors: {}", err.substr(0, err.find('\n'))));
    }
    if (run->truncated) {
        findings.notes.emplace_back(
            "rg output cut at 16 MB: results are partial; narrow the pattern");
    }
    co_return findings;
}

asio::awaitable<ToolResult> run_grep(const Args& args, Ctx& ctx) {
    search::GrepQuery q;
    q.pattern = std::string(args.at("pattern").as_string());
    if (q.pattern.empty()) {
        co_return fail("pattern is empty");
    }
    q.root = args.contains("path") ? ctx.resolve(args.at("path").as_string()) : ctx.cwd;
    q.cwd = ctx.cwd;
    q.scratch = ctx.scratch_dir;
    if (args.contains("glob")) {
        q.glob = std::string(args.at("glob").as_string());
    }
    if (args.contains("context")) {
        q.context = static_cast<int>(
            std::clamp<std::int64_t>(args.at("context").as_int64(), 0, kMaxContext));
    }
    q.case_insensitive = args.contains("case_insensitive") && args.at("case_insensitive").as_bool();
    if (auto globs = search::expand_braces(q.glob); !globs) {
        co_return fail(globs.error());
    }
    const auto max = static_cast<std::size_t>(
        std::max<std::int64_t>(args.contains("max") ? args.at("max").as_int64() : kDefaultMax, 1));
    q.max = max;
    std::error_code ec;
    if (!std::filesystem::exists(q.root, ec)) {
        co_return fail(std::format("{}: no such file or directory", q.root.string()));
    }
    std::expected<search::GrepFindings, std::string> found;
    if (const auto rg = find_program("rg"); !rg.empty()) {
        found = co_await grep_rg(q, rg, ctx);
    } else {
        found = search::grep_fallback(q);
    }
    if (!found) {
        co_return fail(found.error());
    }
    co_return ok(search::render_grep(std::move(*found), max));
}

} // namespace

constexpr std::string_view kGrepSchema = R"json({
    "type": "object",
    "properties": {
        "pattern": {"type": "string", "description": "regex to search for"},
        "path": {"type": "string", "description": "file or directory to search (default: the cwd)"},
        "glob": {"type": "string", "description": "only files matching this glob, e.g. *.ts or src/**/*.{c,h}; !glob excludes"},
        "context": {"type": "integer", "description": "lines of context around each match"},
        "case_insensitive": {"type": "boolean", "description": "ignore case"},
        "max": {"type": "integer", "description": "maximum matches to return (default 200)"}
    },
    "required": ["pattern"]
})json";

Tool grep_tool() {
    return Tool{
        .name = "grep",
        .description =
            "Search file contents with a regex (ripgrep syntax). Use this when you know a name, "
            "string or error text and need every place it occurs; prefer it to reading files one "
            "by one. Honours .gitignore, skips binaries, files over 5 MiB, .git and dependency "
            "dirs. Output: `path:line:text` per match (`path-line-text` for context lines), "
            "paths relative to the cwd, at most `max` matches.",
        .schema = schema(kGrepSchema),
        .run = run_grep,
    };
}

} // namespace lol::tools
