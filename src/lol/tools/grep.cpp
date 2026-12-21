// grep (contracts § 3): `rg --json` when rg is on PATH, else Boost.Regex over the same walk rules.
// Both engines yield GrepFindings and share one renderer, so the model sees one format. rg's output
// is streamed and rg is killed once max matches (and their context) are in; the fallback stops at
// the same point. `def` and `refs` go through the symbol index (tools/index.hpp).

#include "lol/simd/simd.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/index.hpp"
#include "lol/tools/index_git.hpp"
#include "lol/tools/near.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/regex.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <utility>

namespace lol::tools {

namespace search {

namespace {

constexpr std::size_t kMaxFileBytes = 5UZ * 1024 * 1024;
constexpr std::size_t kMaxLineChars = 500;

// The files a search skipped for size: how many, the first few by name (in walk order).
struct BigFiles {
    static constexpr std::size_t kNamed = 5;
    std::size_t count = 0;
    std::vector<std::string> named;

    void add(std::string path) {
        if (named.size() < kNamed) {
            named.push_back(std::move(path));
        }
        ++count;
    }

    [[nodiscard]] std::string note() const {
        std::string names;
        for (const auto& n : named) {
            names += names.empty() ? "" : ", ";
            names += n;
        }
        return std::format(
            "{} files over {} MiB not searched: {}{} (search one with bash: `grep -n "
            "<pattern> <file>`)",
            count,
            kMaxFileBytes >> 20U,
            names,
            count > named.size() ? ", …" : "");
    }
};

// A single rg JSON line past this is not held: the rest of the search is cut with a note.
constexpr std::size_t kMaxJsonLine = 32UZ * 1024 * 1024;

std::string clip(std::string_view line) {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.remove_suffix(1);
    }
    if (line.size() <= kMaxLineChars) {
        return std::string(line);
    }
    // On a character boundary: half a UTF-8 sequence would make the result invalid text.
    return std::string(utf8_prefix(line, kMaxLineChars)) + " …[line cut]";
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

std::vector<std::string_view> split_lines(std::string_view text) {
    std::vector<std::string_view> lines;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        lines.push_back(text.substr(0, nl));
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
    }
    return lines;
}

// The lines at `hits` (0-based, sorted) as matches, with `context` lines around each, merged.
void add_hits(std::span<const std::string_view> lines,
              std::span<const std::size_t> hits,
              int context,
              FileHits& out) {
    const auto ctx = static_cast<std::size_t>(std::max(context, 0));
    std::size_t next = 0; // first line index not yet emitted
    for (const auto hit : hits) {
        if (hit >= lines.size()) {
            continue;
        }
        const auto from = std::max(next, hit >= ctx ? hit - ctx : 0);
        const auto to = std::min(lines.size() - 1, hit + ctx);
        for (auto i = from; i <= to; ++i) {
            const bool match = std::ranges::binary_search(hits, i);
            out.lines.push_back(HitLine{.number = i + 1, .text = clip(lines[i]), .match = match});
        }
        next = to + 1;
    }
}

// Match lines of one file plus `context` lines around each. At most `budget` match lines are kept
// (budget is decremented); the first match past it sets `more` and ends the search of this file
// (it stays in `out`, shown as context when inside the window of the last kept one).
void search_text(std::string_view text,
                 const boost::regex& re,
                 int context,
                 FileHits& out,
                 std::size_t& budget,
                 bool& more) {
    const auto lines = split_lines(text);
    std::vector<std::size_t> hits;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        // A CRLF line ends before its CR: `foo;$` matches it, as rg --crlf does.
        const auto line =
            lines[i].ends_with('\r') ? lines[i].substr(0, lines[i].size() - 1) : lines[i];
        if (boost::regex_search(line.begin(), line.end(), re)) {
            hits.push_back(i);
            if (hits.size() > budget) {
                more = true;
                break;
            }
        }
    }
    if (budget == 0) {
        return; // the first match of this file is past max: nothing of it is shown
    }
    budget -= std::min(budget, hits.size());
    add_hits(lines, hits, context, out);
}

// No regex syntax: the pattern is its own literal, and most files lack it.
bool is_literal(std::string_view pattern) {
    return pattern.find_first_of("\\^$.|?*+()[]{}") == std::string_view::npos;
}

// A literal absent from a big file is found absent through its mapping, without reading it in.
bool mapped_lacks(const std::filesystem::path& abs, std::string_view literal) {
    auto mapped = MappedFile::open(abs);
    if (!mapped) {
        return false; // the read that follows reports it
    }
    const auto at = mapped->find(literal, 0);
    return at && *at == MappedFile::npos;
}

// A pattern neither engine takes, said with the engine's reason and the next move.
std::string bad_regex(std::string_view pattern, std::string_view reason) {
    std::string_view hint;
    if (pattern.find("(?=") != std::string_view::npos ||
        pattern.find("(?!") != std::string_view::npos ||
        pattern.find("(?<=") != std::string_view::npos ||
        pattern.find("(?<!") != std::string_view::npos) {
        hint = "; look-around needs PCRE2: run `rg -P` through bash, or match without it";
    } else if (reason.find("group") != std::string_view::npos ||
               reason.find("parenthesis") != std::string_view::npos) {
        hint = "; to match a literal parenthesis, escape it: `\\(`, `\\)`";
    }
    return std::format("invalid regex `{}`: {}{}", pattern, reason, hint);
}

// rg's reason for a pattern it refused (its `error:` line), or nullopt for any other failure.
std::optional<std::string> rg_regex_error(std::string_view err) {
    if (err.find("regex parse error") == std::string_view::npos) {
        return std::nullopt;
    }
    const auto at = err.find("\nerror: ");
    if (at == std::string_view::npos) {
        return std::string("rg could not parse it");
    }
    const auto line = err.substr(at + 8);
    return std::string(line.substr(0, line.find('\n')));
}

std::string first_line(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) {
        text.pop_back();
    }
    return text.substr(0, text.find('\n'));
}

} // namespace

GlobFilter::GlobFilter(std::string_view glob) {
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

bool GlobFilter::keep(std::string_view rel) const {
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

GlobFilter::Narrowing GlobFilter::narrowing() const {
    Narrowing out;
    if (positives_.empty()) {
        out.prefixes.emplace_back();
        return out;
    }
    bool every_name = true;
    for (const auto& g : positives_) {
        std::string_view p = g;
        if (p.starts_with('/')) {
            p.remove_prefix(1);
        } else if (p.find('/') == std::string_view::npos) {
            out.prefixes.emplace_back(); // a basename at any depth
            out.names.emplace_back(p);
            continue;
        }
        auto split = split_glob(p);
        std::string_view rest = split.rest;
        while (rest.starts_with("**/")) {
            rest.remove_prefix(3);
        }
        if (rest.find('/') == std::string_view::npos && rest != "**") {
            out.names.emplace_back(rest);
        } else {
            every_name = false;
        }
        out.prefixes.push_back(std::move(split.prefix));
    }
    if (!every_name) {
        out.names.clear();
    }
    return out;
}

RgCollector::RgCollector(std::size_t max,
                         int context,
                         std::function<bool(std::string_view path)> keep)
    : max_(max == 0 ? std::numeric_limits<std::size_t>::max() : max)
    , context_(std::max(context, 0))
    , keep_(std::move(keep)) {
}

bool RgCollector::feed(std::string_view chunk) {
    while (!chunk.empty()) {
        const auto nl = chunk.find('\n');
        if (nl == std::string_view::npos) {
            if (partial_.size() + chunk.size() > kMaxJsonLine) {
                return false; // one line bigger than any file rg reads: stop rather than hold it
            }
            partial_ += chunk;
            return true;
        }
        bool go_on = true;
        if (partial_.size() + nl > kMaxJsonLine) {
            return false; // the record ends here, but whole it is past the cap all the same
        }
        if (partial_.empty()) {
            go_on = line(chunk.substr(0, nl));
        } else {
            partial_ += chunk.substr(0, nl);
            go_on = line(partial_);
            partial_.clear();
        }
        if (!go_on) {
            return false;
        }
        chunk.remove_prefix(nl + 1);
    }
    return true;
}

bool RgCollector::line(std::string_view json) {
    boost::system::error_code ec;
    const auto v = boost::json::parse(json, ec);
    if (ec || !v.is_object()) {
        return true; // a cut line
    }
    const auto& o = v.get_object();
    const auto* type = o.if_contains("type");
    const auto* data = o.if_contains("data");
    if (type == nullptr || !type->is_string() || data == nullptr || !data->is_object()) {
        return true;
    }
    const std::string_view t = type->get_string();
    const auto& d = data->get_object();
    std::string path = text_of(d.if_contains("path"));
    if (path.starts_with("./")) {
        path.erase(0, 2);
    }
    if (more_ && (path != last_path_ || t == "end")) {
        return false; // the window after the last kept match is complete
    }
    if (t != "match" && t != "context") {
        return true;
    }
    const auto* num = d.if_contains("line_number");
    if (path.empty() || num == nullptr || !num->is_number() || (keep_ && !keep_(path))) {
        return true;
    }
    const auto number = num->to_number<std::uint64_t>();
    if (more_ && number > last_line_ + static_cast<std::uint64_t>(context_)) {
        return false;
    }
    const bool match = t == "match";
    if (match && !more_) {
        if (kept_ == max_) {
            more_ = true;
            if (path != last_path_) {
                return false; // another file: nothing of it is shown
            }
            // kept: shown as context when inside the window of the last kept match
        } else {
            ++kept_;
            last_path_ = path;
            last_line_ = number;
        }
    }
    if (files_.empty() || files_.back().path != path) {
        files_.push_back(FileHits{.path = std::move(path), .lines = {}});
    }
    files_.back().lines.push_back(
        HitLine{.number = number, .text = clip(text_of(d.if_contains("lines"))), .match = match});
    return !more_ || context_ > 0;
}

GrepFindings RgCollector::finish() && {
    if (!partial_.empty()) {
        (void)line(partial_); // output that ended without a newline
    }
    GrepFindings out;
    out.more = more_;
    out.context = context_ > 0;
    out.context_lines = context_;
    out.files = std::move(files_);
    // context read before a match that was past max: a file with nothing to show
    std::erase_if(out.files,
                  [](const FileHits& f) { return std::ranges::none_of(f.lines, &HitLine::match); });
    return out;
}

GrepFindings parse_rg_json(std::string_view json_lines) {
    RgCollector all(0, 0, {});
    (void)all.feed(json_lines);
    return std::move(all).finish();
}

std::expected<GrepFindings, std::string> grep_fallback(const GrepQuery& q) {
    if (auto guard = check_regex(q.pattern); !guard) {
        return std::unexpected(guard.error());
    }
    if (auto globs = expand_braces(q.glob); !globs) {
        return std::unexpected(globs.error());
    }
    const auto flags = static_cast<boost::regex::flag_type>(
        boost::regex::perl | (q.case_insensitive ? boost::regex::icase : 0));
    boost::regex re;
    try {
        re.assign(q.pattern, flags);
    } catch (const boost::regex_error& err) { // once per call, before any file is read
        const std::string_view what = err.what();
        const auto reason = what.substr(0, what.find(".  ")); // without the echoed pattern
        return std::unexpected(bad_regex(q.pattern, reason));
    }
    GrepFindings out;
    out.context = q.context > 0;
    out.context_lines = q.context;
    std::size_t unreadable = 0;
    BigFiles big;
    bool too_complex = false;
    const GlobFilter filter(q.glob);
    const bool literal = !q.case_insensitive && is_literal(q.pattern);
    auto budget = q.max == 0 ? std::numeric_limits<std::size_t>::max() : q.max;
    auto search_file = [&](const std::filesystem::path& abs) {
        std::error_code size_ec;
        const auto size = std::filesystem::file_size(abs, size_ec);
        if (!size_ec && size > kMaxFileBytes) {
            big.add(display_path(abs, q.cwd));
            return true;
        }
        if (literal && !size_ec && size > kMapAboveBytes && mapped_lacks(abs, q.pattern)) {
            return true;
        }
        // Plain reads of what is searched: a file truncated by another process mid-search gives
        // short data, never a fault inside the regex engine.
        auto read = read_file_upto(abs, kMaxFileBytes);
        if (!read) {
            ++unreadable;
            return true;
        }
        if (!*read) {
            big.add(display_path(abs, q.cwd)); // grew past the cap after the stat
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
            search_text(*content, re, q.context, hits, budget, out.more);
        } catch (const std::runtime_error&) {
            too_complex = true; // Boost.Regex's own backtracking limit tripped: say so, stop
            return false;
        }
        if (!hits.lines.empty()) {
            out.files.push_back(std::move(hits));
        }
        return !out.more && !q.stop.stop_requested();
    };
    std::error_code ec;
    if (std::filesystem::is_regular_file(q.root, ec)) {
        // An explicitly named file is searched whatever the glob says (as rg does).
        (void)search_file(q.root);
    } else {
        const PrefixGate gate(filter.narrowing().prefixes);
        WalkOptions options{.root = q.root,
                            .skip = {q.scratch},
                            .gitignore = true,
                            .tracked = q.tracked,
                            .keep = [&filter](std::string_view rel) { return filter.keep(rel); },
                            .pool = q.pool,
                            .stop = q.stop};
        // Always gated, even when one alternative covers everything: a prefix another
        // alternative names (`{dist/*.cpp,*.hpp}`) must still be `named`, or it is pruned.
        options.enter = gate;
        const auto stats = walk(options, [&](const WalkEntry& e) { return search_file(e.path); });
        unreadable += stats.unreadable_dirs;
        if (const auto note = pruned_note(stats.pruned); !note.empty()) {
            out.notes.push_back(note);
        }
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
    if (big.count > 0) {
        out.notes.push_back(big.note());
    }
    return out;
}

GrepFindings findings_at(std::span<const Site> sites, const GrepQuery& q) {
    GrepFindings out;
    out.context = q.context > 0;
    out.context_lines = q.context;
    const auto max = q.max == 0 ? std::numeric_limits<std::size_t>::max() : q.max;
    std::size_t kept = 0;
    for (auto at = sites.begin(); at != sites.end() && !out.more;) {
        const auto path = at->path;
        const auto end =
            std::find_if(at, sites.end(), [&](const Site& s) { return s.path != path; });
        auto read = read_file_upto(path, kMaxFileBytes);
        const std::optional<std::string> text = read ? std::move(*read) : std::nullopt;
        if (!text) {
            out.notes.push_back(std::format("{}: could not be read", display_path(path, q.cwd)));
            at = end;
            continue;
        }
        const auto lines = split_lines(*text);
        std::vector<std::size_t> hits;
        for (; at != end; ++at) {
            if (kept == max) {
                out.more = true;
                break;
            }
            hits.push_back(at->line - 1);
            ++kept;
        }
        FileHits fh{.path = display_path(path, q.cwd), .lines = {}};
        add_hits(lines, hits, q.context, fh);
        if (!fh.lines.empty()) {
            out.files.push_back(std::move(fh));
        }
    }
    return out;
}

std::string render_grep(GrepFindings findings, std::size_t max, std::string_view next_call) {
    std::ranges::sort(findings.files, {}, &FileHits::path);
    std::size_t total = 0;
    for (auto& f : findings.files) {
        std::ranges::sort(f.lines, {}, &HitLine::number);
        total += static_cast<std::size_t>(std::ranges::count_if(f.lines, &HitLine::match));
    }
    std::string out;
    std::size_t shown = 0;
    std::string first_quoted;
    for (const auto& f : findings.files) {
        if (shown >= max) {
            break;
        }
        const auto path = quoted_name(f.path);
        if (first_quoted.empty() && path.starts_with('"')) {
            first_quoted = path;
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
                               path,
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
    } else if (findings.more || total > shown) {
        out += std::format("{}+ matches, the first {} shown; narrow the pattern or raise max{}{}\n",
                           shown,
                           shown,
                           next_call.empty() ? "" : ": ",
                           next_call);
    }
    if (!first_quoted.empty() && total > 0) {
        out += quoted_note(first_quoted) + "\n";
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

// rg is killed after this long without output (no wall-clock limit: a big tree may take long).
constexpr std::chrono::milliseconds kRgSilence{60'000};
constexpr std::int64_t kDefaultMax = 200;
constexpr std::int64_t kMaxMax = 20'000;
constexpr std::int64_t kMaxContext = 20;

// Whether git tracks a directory called `name` anywhere under the root.
bool tracks_dir_named(const search::Tracked* tracked, std::string_view name) {
    return tracked != nullptr && std::ranges::any_of(tracked->dirs, [name](const std::string& d) {
               return std::string_view(d).substr(d.rfind('/') + 1) == name;
           });
}

// What rg leaves out without a word, found by the walk the fallback runs (its rules, so both
// engines say the same): the prunable directories it never enters and the files over its size cap.
// Lists the directories and stats each kept file on the helpers; reads no file.
struct LeftOut {
    std::vector<std::string> pruned;
    search::BigFiles big;
};

LeftOut left_out_by_rg(const search::GrepQuery& q,
                       const boost::asio::any_io_executor& pool,
                       const std::stop_token& stop) {
    const search::GlobFilter filter(q.glob);
    search::WalkOptions options{.root = q.root,
                                .skip = {q.scratch},
                                .gitignore = true,
                                .tracked = q.tracked,
                                .keep =
                                    [&filter, &q](std::string_view rel) {
                                        if (!filter.keep(rel)) {
                                            return false;
                                        }
                                        std::error_code ec;
                                        const auto size =
                                            std::filesystem::file_size(q.root / rel, ec);
                                        return !ec && size > search::kMaxFileBytes;
                                    },
                                .pool = pool,
                                .stop = stop};
    options.enter = search::PrefixGate(filter.narrowing().prefixes);
    LeftOut out;
    auto stats = search::walk(options, [&out, &q](const search::WalkEntry& e) {
        out.big.add(search::display_path(e.path, q.cwd));
        return true;
    });
    out.pruned = std::move(stats.pruned);
    return out;
}

// Whether `root` (a glob's literal prefix) is one a walk from the search root would enter: false
// when it is missing or an enclosing .gitignore ignores it (rg searches a root it is given
// regardless). Reads the enclosing ignore files alone, never the tree below the prefix.
bool reachable(const std::filesystem::path& root, const search::GrepQuery& q) {
    std::error_code ec;
    if (!std::filesystem::exists(root, ec)) {
        return false;
    }
    if (!std::filesystem::is_directory(root, ec)) {
        return true; // a file named outright is searched, as rg does
    }
    return !search::root_ignored(
        search::WalkOptions{.root = root, .gitignore = true, .ignore_base = q.root});
}

asio::awaitable<std::expected<search::GrepFindings, std::string>>
grep_rg(const search::GrepQuery& q, const std::filesystem::path& rg, const Ctx& ctx) {
    std::vector<std::string> argv{rg.string(),
                                  "--json",
                                  "--no-config",
                                  "--hidden",
                                  "--no-require-git",
                                  "--crlf",
                                  "--max-filesize",
                                  "5M"};
    std::vector<std::string_view> excluded; // directory names rg never enters below a root
    for (const auto name : search::pruned_names()) {
        argv.emplace_back("--glob");
        argv.push_back(std::format("!{}/", name));
        excluded.push_back(name);
    }
    // A prunable name is excluded only when git tracks no directory of that name; a tracked one is
    // searched (an untracked twin elsewhere then is too: rg's globs go by name).
    for (const auto name : search::prunable_names()) {
        if (!tracks_dir_named(q.tracked.get(), name)) {
            argv.emplace_back("--glob");
            argv.push_back(std::format("!{}/", name));
            excluded.push_back(name);
        }
    }
    if (!q.tracked || q.tracked->files.empty()) {
        argv.emplace_back("--glob");
        argv.emplace_back("!*.min.js");
    }
    // lol's scratch and its state dir (a dotfiles repo at $HOME holds ~/.lol), as walk() skips
    // them.
    // The paths are literal: a `[`, `*` or `{` in a directory name is escaped, never a glob.
    const auto exclude = [&argv, &q](const std::filesystem::path& path, std::string_view tail) {
        const auto rel =
            path.empty() ? std::string() : path.lexically_relative(q.root).generic_string();
        if (rel.empty() || rel == "." || rel.starts_with("..")) {
            return;
        }
        std::string literal;
        for (const char c : rel) {
            if (std::string_view("\\*?[]{}!").contains(c)) {
                literal += '\\';
            }
            literal += c;
        }
        argv.emplace_back("--glob");
        argv.push_back(std::format("!/{}{}", literal, tail));
    };
    auto skipped = search::lol_state_dirs();
    skipped.push_back(q.scratch);
    for (const auto& dir : skipped) {
        exclude(dir, "/");
    }
    for (const auto& file : search::lol_state_files()) {
        exclude(file, "");
    }
    if (q.case_insensitive) {
        argv.emplace_back("-i");
    }
    if (q.context > 0) {
        argv.emplace_back("-C");
        argv.push_back(std::to_string(q.context));
    }
    std::error_code kind_ec;
    const bool one_file = std::filesystem::is_regular_file(q.root, kind_ec);
    // A positive rg --glob overrides .gitignore (it whitelists ignored files), so a positive glob
    // is pushed down as search paths (its literal prefixes) and an rg type (its basename
    // patterns: types never override ignores), and keep() filters the stream exactly.
    const search::GlobFilter filter(q.glob);
    const bool positive_glob = !q.glob.empty() && !q.glob.starts_with('!');
    if (!q.glob.empty() && !positive_glob) {
        argv.emplace_back("--glob");
        argv.push_back(q.glob);
    }
    std::vector<std::filesystem::path> roots{q.root};
    if (positive_glob && !one_file) {
        auto narrow = filter.narrowing();
        if (!narrow.names.empty()) {
            for (const auto& name : narrow.names) {
                argv.emplace_back("--type-add");
                argv.push_back(std::format("lolglob:{}", name));
            }
            argv.emplace_back("--type");
            argv.emplace_back("lolglob");
        }
        if (search::PrefixGate(narrow.prefixes).everything()) {
            // One alternative covers everything, but a prefix another one names through an
            // excluded directory (`{dist/*.cpp,*.hpp}`) is not reached from the root: it is
            // searched as a root of its own, as a walk enters a named prefix.
            std::ranges::sort(narrow.prefixes);
            std::string_view outer; // a prefix already added covers every one below it
            for (const auto& p : narrow.prefixes) {
                if (!outer.empty() && p.starts_with(outer) &&
                    (p.size() == outer.size() || p[outer.size()] == '/')) {
                    continue;
                }
                const bool through_excluded = std::ranges::any_of(
                    std::views::split(std::string_view(p), '/'), [&excluded](auto part) {
                        return std::ranges::contains(excluded, std::string_view(part));
                    });
                if (!p.empty() && through_excluded && reachable(q.root / p, q)) {
                    roots.push_back(q.root / p);
                    outer = p;
                }
            }
        } else {
            roots.clear();
            std::ranges::sort(narrow.prefixes);
            std::string_view outer; // a prefix already searched covers every one below it
            for (const auto& p : narrow.prefixes) {
                const bool covered =
                    !roots.empty() &&
                    (p == outer || (p.starts_with(outer) && p[outer.size()] == '/'));
                // rg searches a root it is given even when an enclosing .gitignore ignores it;
                // only a prefix a walk would enter is one (the fallback's rule).
                if (!covered && reachable(q.root / p, q)) {
                    roots.push_back(q.root / p);
                    outer = p;
                }
            }
        }
    }
    if (roots.empty()) {
        co_return search::GrepFindings{}; // no prefix exists: nothing to search (rg would read .)
    }
    argv.emplace_back("-e");
    argv.push_back(q.pattern);
    argv.emplace_back("--");
    for (const auto& root : roots) {
        auto target = root == q.cwd ? std::string(".") : search::display_path(root, q.cwd);
        if (target.starts_with('-')) {
            target.insert(0, "./"); // rg reads stdin for `-`, even after `--`
        }
        argv.push_back(std::move(target));
    }
    search::RgCollector collector(
        q.max, q.context, [&q, &filter, positive_glob, one_file](std::string_view path) {
            if (!positive_glob || one_file) {
                return true; // a named file is searched whatever the glob
            }
            const auto rel = (q.cwd / path).lexically_normal().lexically_relative(q.root);
            return filter.keep(rel.generic_string());
        });
    SpawnSpec spec{.argv = std::move(argv),
                   .cwd = q.cwd,
                   .env = child_environment({.strip = ctx.services.secret_env, .set = {}}),
                   .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}};
    // feed() stops for one of two reasons: the window after the last kept match is complete
    // (findings.more says so), or one rg record was past kMaxJsonLine. Only the second leaves
    // `more` unset, and the result must then say it is incomplete.
    bool stopped = false;
    auto run = co_await stream_command(
        std::move(spec),
        // by reference: the stream ends before this frame does
        [&collector, &stopped](std::string_view chunk) {
            stopped = !collector.feed(chunk);
            return !stopped;
        },
        kRgSilence);
    if (!run) {
        co_return std::unexpected(
            std::format("grep: {}; narrow the path or the pattern", run.error()));
    }
    auto findings = std::move(collector).finish();
    if (stopped && !findings.more) {
        findings.notes.push_back(std::format(
            "the search stopped early: one matching line is over {} MiB; the results above are "
            "incomplete; narrow the path or the glob to skip that file",
            search::kMaxJsonLine / (1024UZ * 1024)));
    }
    if (!run->stopped && run->exit_code >= 2) {
        if (auto reason = search::rg_regex_error(run->err)) {
            co_return std::unexpected(search::bad_regex(q.pattern, *reason));
        }
        if (findings.files.empty()) {
            co_return std::unexpected(std::format("rg failed: {}", search::first_line(run->err)));
        }
        findings.notes.push_back(
            std::format("rg reported errors: {}", search::first_line(run->err)));
    }
    // A file named outright is searched whatever its size. A result cut by max is partial and
    // says so: the tree past where rg stopped is not walked for what it left out (the fallback
    // stops its walk there too).
    LeftOut left;
    if (!one_file && !findings.more) {
        const auto& pool = ctx.services.blocking;
        left = co_await offload(pool, [&q, &pool](const std::stop_token& stop) {
            return left_out_by_rg(q, pool, stop);
        });
    }
    if (const auto note = search::pruned_note(left.pruned); !note.empty()) {
        findings.notes.push_back(note);
    }
    if (left.big.count > 0) {
        findings.notes.push_back(left.big.note());
    }
    co_return findings;
}

asio::awaitable<std::expected<search::GrepFindings, std::string>>
run_search(const search::GrepQuery& q, const Ctx& ctx) {
    if (const auto rg = find_program("rg"); !rg.empty()) {
        co_return co_await grep_rg(q, rg, ctx);
    }
    co_return co_await offload(ctx.services.blocking, [&q, &ctx](std::stop_token stop) {
        auto own = q;
        own.pool = ctx.services.blocking;
        own.stop = std::move(stop);
        return search::grep_fallback(own);
    });
}

// The symbol index of the tree the search runs in, brought up to date: in a repo, tracked files by
// blob id and changed or untracked ones by their bytes; outside one, every source file under the
// search root by its bytes. The repo is the one holding the search root (a worktree worker's own
// checkout, not the main one), and each tree has its own index and cache file. Returns the index
// and the directory its paths are relative to.
struct Indexed {
    std::shared_ptr<symbols::Index> index;
    std::filesystem::path base;
};

asio::awaitable<std::expected<Indexed, std::string>> symbol_index(const search::GrepQuery& q,
                                                                  const Ctx& ctx) {
    std::error_code ec;
    const auto dir = std::filesystem::is_directory(q.root, ec) ? q.root : q.root.parent_path();
    auto top = co_await gitq::toplevel(dir, ctx);
    if (!top) {
        co_return std::unexpected(std::move(top.error()));
    }
    std::filesystem::path base = top->value_or(dir);
    std::optional<gitq::RepoFiles> files;
    if (*top) {
        auto listed = co_await gitq::repo_files(base, ctx);
        if (!listed) {
            co_return std::unexpected(std::move(listed.error()));
        }
        files = std::move(*listed);
    }
    std::vector<symbols::Source> sources;
    if (files) {
        auto skip = ctx.scratch_dir.lexically_relative(base).generic_string();
        if (skip.starts_with("..") || skip == ".") {
            skip.clear();
        }
        sources = symbols::sources_of(*files, skip);
    }
    auto index = symbols::index_for(
        ctx.scratch_dir / "index" /
        std::format("symbols-{:016x}.tsv", hash_bytes(base.lexically_normal().native())));
    const auto& pool = ctx.services.blocking;
    co_await offload(pool, [&](std::stop_token stop) {
        if (!files) {
            (void)search::walk(
                search::WalkOptions{
                    .root = base,
                    .skip = {q.scratch},
                    .gitignore = true,
                    .keep =
                        [](std::string_view rel) { return symbols::language_of(rel).has_value(); },
                    .pool = pool,
                    .stop = stop},
                [&](const search::WalkEntry& e) {
                    sources.push_back(symbols::Source{.path = e.rel, .oid = {}});
                    return true;
                });
        }
        return index->refresh(base, sources, pool, stop);
    });
    co_return Indexed{.index = std::move(index), .base = std::move(base)};
}

// Where `name` is defined, inside the search root and the glob, as absolute sites by path, line.
std::vector<search::Site> definition_sites(const symbols::Index& index,
                                           const std::filesystem::path& base,
                                           const search::GrepQuery& q,
                                           std::string_view name) {
    const search::GlobFilter filter(q.glob);
    std::error_code ec;
    const bool one_file = std::filesystem::is_regular_file(q.root, ec);
    std::vector<search::Site> sites;
    for (const auto& hit : index.find(name)) {
        auto abs = (base / hit.path).lexically_normal();
        if (one_file) {
            if (abs != q.root) {
                continue;
            }
        } else {
            const auto rel = abs.lexically_relative(q.root).generic_string();
            if (rel.empty() || rel.starts_with("..") || !filter.keep(rel)) {
                continue;
            }
        }
        sites.push_back(search::Site{.path = std::move(abs), .line = hit.line});
    }
    std::ranges::sort(sites, [](const search::Site& a, const search::Site& b) {
        return std::tie(a.path, a.line) < std::tie(b.path, b.line);
    });
    return sites;
}

// The last component of a symbol (`Foo::bar` → bar) as a whole word, its regex syntax escaped.
// `\b` stands only beside a word character: `empty?`, `save!` and `$x` end or start on a
// character `\b` cannot sit next to. An edge on a non-ASCII character (`café`, `été`) is a letter
// to rg and none to the fallback's byte regex, so neither engine's `\b` holds there: the edge is
// "the line's start (end) or a character that is no word character" instead, the same to both.
std::string word_pattern(std::string_view name) {
    const auto at = name.find_last_of(":.");
    if (at != std::string_view::npos) {
        name.remove_prefix(at + 1);
    }
    // The boundary beside an edge character `c`: `\b`, the look-free one for a non-ASCII
    // character, or none.
    const auto edge = [](char c, std::string_view wide) -> std::string_view {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_') {
            return "\\b";
        }
        return (static_cast<unsigned char>(c) & 0x80U) != 0 ? wide : std::string_view();
    };
    std::string out;
    if (!name.empty()) {
        out = edge(name.front(), "(?:^|[^\\w])");
    }
    for (const char c : name) {
        if (std::string_view("\\^$.|?*+()[]{}").find(c) != std::string_view::npos) {
            out += '\\';
        }
        out += c;
    }
    if (!name.empty()) {
        out += edge(name.back(), "(?:[^\\w]|$)");
    }
    return out;
}

// The same call with twice the max: what a cut result tells the model to run next.
std::string next_call(const Args& args, std::string_view key, std::size_t max) {
    boost::json::object next;
    next[key] = args.at(key);
    for (const auto* kept : {"path", "glob", "context", "case_insensitive"}) {
        if (args.contains(kept)) {
            next[kept] = args.at(kept);
        }
    }
    next["max"] = 2 * max;
    return "grep " + boost::json::serialize(next);
}

asio::awaitable<ToolResult> symbol_lookup(
    search::GrepQuery q, const std::string& name, bool refs, const Args& args, const Ctx& ctx) {
    auto indexed = co_await symbol_index(q, ctx);
    if (!indexed) {
        co_return fail(indexed.error());
    }
    const auto& [index, base] = *indexed;
    const auto defs = definition_sites(*index, base, q, name);
    if (!refs) {
        if (defs.empty()) {
            std::string near;
            for (const auto& n : index->near_names(name, 3)) {
                near += std::format("{}grep {{def: \"{}\"}}", near.empty() ? "" : ", ", n);
            }
            co_return ok(std::format(
                "no definition of `{}` found{}; grep {{refs: \"{}\"}} lists where it is used",
                name,
                near.empty() ? "" : "; did you mean " + near,
                name));
        }
        auto found = co_await offload(
            ctx.services.blocking, [&](std::stop_token) { return search::findings_at(defs, q); });
        co_return ok(search::render_grep(std::move(found), q.max, next_call(args, "def", q.max)));
    }
    // Uses: the word anywhere, less the lines that define it.
    const auto shown_max = q.max;
    q.pattern = word_pattern(name);
    q.case_insensitive = false;
    q.max = shown_max + defs.size();
    auto found = co_await run_search(q, ctx);
    if (!found) {
        co_return fail(found.error());
    }
    std::set<std::pair<std::string, std::uint64_t>> at_def;
    for (const auto& d : defs) {
        at_def.emplace(search::display_path(d.path, q.cwd), d.line);
    }
    for (auto& f : found->files) {
        for (auto& line : f.lines) {
            if (line.match && at_def.contains({f.path, line.number})) {
                line.match = false; // a definition, shown as context when inside a window
            }
        }
        if (!found->context) {
            std::erase_if(f.lines, [](const search::HitLine& l) { return !l.match; });
        }
    }
    std::erase_if(found->files, [](const search::FileHits& f) {
        return std::ranges::none_of(f.lines, &search::HitLine::match);
    });
    if (name.find("::") != std::string::npos) {
        found->notes.emplace_back(
            "matched by the last name alone: each line is a candidate, not a resolved use "
            "(`Other::bar` may be another function, `Alias::bar` the same one)");
    }
    co_return ok(
        search::render_grep(std::move(*found), shown_max, next_call(args, "refs", shown_max)));
}

asio::awaitable<ToolResult> run_grep(const Args& args, Ctx& ctx) {
    search::GrepQuery q;
    if (args.contains("pattern")) {
        q.pattern = std::string(args.at("pattern").as_string());
    }
    const auto symbol = [&](const char* key) {
        return args.contains(key) ? std::string(args.at(key).as_string()) : std::string();
    };
    const auto def = symbol("def");
    const auto refs = symbol("refs");
    if (q.pattern.empty() && def.empty() && refs.empty()) {
        co_return fail("give one of pattern, def or refs");
    }
    if (!def.empty() + !refs.empty() + !q.pattern.empty() > 1) {
        co_return fail("give one of pattern, def or refs, not several");
    }
    q.root = args.contains("path") ? ctx.resolve(args.at("path").as_string()) : ctx.cwd;
    if (search::in_lol_state(q.root)) {
        co_return fail(search::lol_state_refused(search::display_path(q.root, ctx.cwd)));
    }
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
    // Bounded whatever the call asks: every kept line is held until rendering (500 chars each).
    q.max = static_cast<std::size_t>(std::clamp<std::int64_t>(
        args.contains("max") ? args.at("max").as_int64() : kDefaultMax, 1, kMaxMax));
    std::error_code ec;
    if (!std::filesystem::exists(q.root, ec)) {
        const auto near = nearest_path(q.root);
        co_return fail(std::format(
            "{}: no such file or directory{}",
            search::display_path(q.root, q.cwd),
            near ? std::format("; did you mean path \"{}\"?", search::display_path(*near, q.cwd))
                 : std::string()));
    }
    if (std::filesystem::is_directory(q.root, ec)) {
        auto tracked = co_await gitq::tracked_prunables(q.root, ctx);
        if (!tracked) {
            co_return fail(tracked.error());
        }
        q.tracked = std::move(*tracked);
    }
    if (!def.empty() || !refs.empty()) {
        co_return co_await symbol_lookup(
            std::move(q), def.empty() ? refs : def, !refs.empty(), args, ctx);
    }
    auto found = co_await run_search(q, ctx);
    if (!found) {
        co_return fail(found.error());
    }
    co_return ok(search::render_grep(std::move(*found), q.max, next_call(args, "pattern", q.max)));
}

} // namespace

constexpr std::string_view kGrepSchema = R"json({
    "type": "object",
    "properties": {
        "pattern": {"type": "string"},
        "def": {"type": "string", "description": "a symbol: where it is defined"},
        "refs": {"type": "string", "description": "a symbol: where it is used"},
        "path": {"type": "string", "description": "default: the cwd"},
        "glob": {"type": "string", "description": "only these files, e.g. src/**/*.{c,h}; !glob excludes"},
        "context": {"type": "integer", "description": "lines around a match"},
        "case_insensitive": {"type": "boolean"},
        "max": {"type": "integer", "description": "default 200"}
    }
})json";

Tool grep_tool() {
    return Tool{
        .name = "grep",
        .description =
            "Search file contents by regex (ripgrep syntax), .gitignore honoured. Prefer it to "
            "reading files one by one. Gives `path:line:text`.",
        .schema = schema(kGrepSchema),
        .run = run_grep,
    };
}

} // namespace lol::tools
