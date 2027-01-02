// grep (contracts § 3): `rg --json` when rg is on PATH, else Boost.Regex over the same walk rules.
// Both engines yield GrepFindings and share one renderer, so the model sees one format. rg's output
// is streamed and rg is killed once it is far past max; the fallback reads its files side by side
// and stops at max. `def` and `refs` go through the code graph where there is one
// (tools/grep_graph.hpp), else through lol's own symbol index (tools/index.hpp).

#include "lol/config/scrub.hpp"
#include "lol/simd/simd.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/code_index.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/grep_graph.hpp"
#include "lol/tools/index.hpp"
#include "lol/tools/index_git.hpp"
#include "lol/tools/near.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/regex.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

namespace lol::tools {

namespace search {

namespace {

constexpr std::size_t kMaxFileBytes = 5UZ * 1024 * 1024;
// A file the call names is searched up to this, read whole: a log of a build is over 5 MiB.
constexpr std::size_t kMaxNamedBytes = 256UZ * 1024 * 1024;
constexpr std::size_t kMaxLineChars = 500;

// Files whose name says they hold no text: not searched, nor named among those left out for size.
constexpr std::array<std::string_view, 46> kBinaryExtensions{
    "png", "jpg", "jpeg", "gif", "webp", "avif",  "bmp", "ico",   "icns", "tif",   "tiff", "heic",
    "psd", "pdf", "zip",  "gz",  "tgz",  "bz2",   "xz",  "zst",   "7z",   "rar",   "tar",  "jar",
    "war", "o",   "a",    "so",  "dll",  "dylib", "exe", "class", "pyc",  "wasm",  "woff", "woff2",
    "ttf", "otf", "eot",  "mp3", "ogg",  "wav",   "mp4", "mov",   "webm", "sqlite"};

bool named_binary(std::string_view path) {
    const auto dot = path.rfind('.');
    if (dot == std::string_view::npos) {
        return false;
    }
    std::string ext(path.substr(dot + 1));
    std::ranges::transform(ext, ext.begin(), [](char c) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    });
    return std::ranges::contains(kBinaryExtensions, std::string_view(ext));
}

// git's rule on the file itself: a NUL in its first 8 KiB, but for the UTF-16 rg decodes by its
// byte order mark. A file that cannot be read is none (the search that follows says so).
bool holds_binary(const std::filesystem::path& p) {
    const UniqueFd fd(::open(p.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    std::array<char, kBinarySniffBytes> head{};
    const auto n = fd ? ::pread(fd.get(), head.data(), head.size(), 0) : 0;
    const std::string_view bytes(head.data(), n > 0 ? static_cast<std::size_t>(n) : 0);
    return looks_binary(bytes) && !bytes.starts_with("\xFF\xFE") && !bytes.starts_with("\xFE\xFF");
}

std::string binary_note(std::string_view shown) {
    return std::format("{} is a binary file: not searched (bash: `grep -a`)", shown);
}

// The files a search skipped for size.
std::string big_note(const FirstFew& big) {
    return std::format("{} files over {} MiB not searched: {} (name one as the path to search it)",
                       big.count,
                       kMaxFileBytes >> 20U,
                       big.list());
}

// A single rg JSON line past this is not held: the rest of the search is cut with a note.
constexpr std::size_t kMaxJsonLine = 32UZ * 1024 * 1024;

// A long line cut to kMaxLineChars around its match (at byte `at`): the head of a minified file's
// one line would hide the very text that was asked for.
std::string clip(std::string_view line, std::size_t at, const config::Scrubber* known) {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.remove_suffix(1);
    }
    if (line.size() <= kMaxLineChars) {
        return std::string(line);
    }
    constexpr std::size_t kLead = 100; // shown before a match further in
    std::string out;
    if (at < line.size() && at > kMaxLineChars / 2) {
        const auto rest = config::last_bytes(line, line.size() - (at - kLead), known);
        out = std::format("[{} chars cut]… ", line.size() - rest.size());
        line = rest;
    }
    const auto shown = config::first_bytes(line, kMaxLineChars, known);
    out += shown;
    if (shown.size() < line.size()) {
        out += " …[line cut]";
    }
    return out;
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

// The byte of its line where an rg match record's first match starts.
std::size_t first_match_at(const boost::json::object& data) {
    const auto* all = data.if_contains("submatches");
    if (all == nullptr || !all->is_array() || all->get_array().empty()) {
        return 0;
    }
    const auto* first = all->get_array().front().if_object();
    const auto* start = first == nullptr ? nullptr : first->if_contains("start");
    return start == nullptr || !start->is_int64() || start->get_int64() < 0
               ? 0
               : static_cast<std::size_t>(start->get_int64());
}

// A matching line of a file: its number, where it starts, and the byte of it its first match
// starts at.
struct LineHit {
    std::uint64_t number = 0;
    std::size_t begin = 0;
    std::size_t at = 0;
};

// The lines at `hits` (in order, each once) as matches, with `context` lines around each, merged.
void add_hits(std::string_view text,
              std::span<const LineHit> hits,
              int context,
              const config::Scrubber* known,
              FileHits& out) {
    const auto around = static_cast<std::uint64_t>(std::max(context, 0));
    std::uint64_t number = 1; // the first line not yet shown, and where it starts
    std::size_t begin = 0;
    for (std::size_t next = 0; next < hits.size();) {
        auto from = hits[next].begin;
        auto first = hits[next].number;
        for (std::uint64_t back = 0; back < around && first > number; ++back, --first) {
            const auto nl = from >= 2 ? text.rfind('\n', from - 2) : std::string_view::npos;
            from = nl == std::string_view::npos ? 0 : nl + 1;
        }
        if (first > number) {
            number = first;
            begin = from;
        }
        for (auto last = hits[next].number + around; number <= last && begin < text.size();
             ++number) {
            const auto end = std::min(text.find('\n', begin), text.size());
            const bool match = next < hits.size() && hits[next].number == number;
            out.lines.push_back(HitLine{
                .number = number,
                .text = clip(text.substr(begin, end - begin), match ? hits[next].at : 0, known),
                .match = match});
            if (match) {
                last = number + around;
                ++next;
            }
            begin = end + 1;
        }
    }
}

// A pattern as the fallback looks for it.
struct Matcher {
    boost::regex re;
    // What every matching line holds as it stands ("": unknown): lines without it are never given
    // to the engine, and one with it is a match when that is all of the pattern.
    std::string literal;
    bool only_literal = false;
    // For a line with more than ASCII in it: the engine takes a byte for a character.
    std::optional<Alphabet> alphabet;
    boost::regex narrow_re;
    const config::Scrubber* known = nullptr; // GrepQuery::known
};

// No regex syntax: the pattern is its own literal.
bool is_literal(std::string_view pattern) {
    return pattern.find_first_of("\\^$.|?*+()[]{}") == std::string_view::npos;
}

// Match lines of one file plus `context` lines around each. At most `budget` of them are kept, and
// the first past it sets `more` and ends the search of this file (it stays in `out`, shown as
// context when inside the window of the last kept one). `too_long`: a line of over kMaxFileBytes
// with more than ASCII in it was left out. Returns how many matched.
std::size_t search_text(std::string_view text,
                        const Matcher& matcher,
                        int context,
                        FileHits& out,
                        std::size_t budget,
                        bool& more,
                        bool& too_long) {
    std::vector<LineHit> hits;
    boost::cmatch m;
    std::string narrowed;
    std::uint64_t number = 1; // of the line that starts at `counted`
    std::size_t counted = 0;
    for (std::size_t begin = 0; begin < text.size();) {
        std::size_t at = 0;
        if (!matcher.literal.empty()) {
            const auto found = simd::find_literal(text.substr(begin), matcher.literal);
            if (found == simd::kNpos) {
                break;
            }
            const auto nl = text.substr(begin, found).rfind('\n');
            const auto line = nl == std::string_view::npos ? 0 : nl + 1;
            begin += line;
            at = found - line;
        }
        const auto end = std::min(text.find('\n', begin), text.size());
        bool hit = matcher.only_literal;
        if (!hit) {
            // A CRLF line ends before its CR: `foo;$` matches it, as rg --crlf does.
            auto line = text.substr(begin, end - begin);
            line.remove_suffix(line.ends_with('\r') ? 1 : 0);
            const bool wide = matcher.alphabet && !is_ascii(line);
            if (wide && line.size() > kMaxFileBytes) {
                too_long = true; // it needs as much room again
                begin = end + 1;
                continue;
            }
            std::string_view subject = line;
            if (wide) {
                matcher.alphabet->narrow(line, narrowed);
                subject = narrowed;
            }
            hit = boost::regex_search(subject.data(),
                                      subject.data() + subject.size(),
                                      m,
                                      wide ? matcher.narrow_re : matcher.re);
            at = hit ? static_cast<std::size_t>(m.position()) : 0;
            at = hit && wide ? offset_of(line, at) : at;
        }
        if (hit) {
            number += static_cast<std::uint64_t>(
                std::ranges::count(text.substr(counted, begin - counted), '\n'));
            counted = begin;
            hits.push_back({.number = number, .begin = begin, .at = at});
            if (hits.size() > budget) {
                more = true;
                break;
            }
        }
        begin = end + 1;
    }
    if (budget == 0) {
        return hits.size(); // the first match of this file is past max: nothing of it is shown
    }
    add_hits(text, hits, context, matcher.known, out);
    return hits.size();
}

// Whether a pattern asks for a line break: `\n`, `\R` (or the character) outside a class, where
// `[^\n]` is common and harmless. Neither engine matches past the end of a line.
bool spans_lines(std::string_view pattern) {
    bool in_class = false;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        const bool escaped = pattern[i] == '\\' && i + 1 < pattern.size();
        if (!in_class &&
            (pattern[i] == '\n' || (escaped && (pattern[i + 1] == 'n' || pattern[i + 1] == 'R')))) {
            return true;
        }
        if (escaped) {
            ++i;
        } else if (pattern[i] == '[') {
            in_class = true;
        } else if (pattern[i] == ']') {
            in_class = false;
        }
    }
    return false;
}

// A pattern neither engine takes, said with the engine's reason and the next move.
std::string bad_regex(std::string_view pattern, std::string_view reason) {
    std::string_view hint;
    if (spans_lines(pattern)) {
        hint = "; search for one of its lines, with context for the rest, or run `rg -U` through "
               "bash";
    } else if (pattern.find("(?=") != std::string_view::npos ||
               pattern.find("(?!") != std::string_view::npos ||
               pattern.find("(?<=") != std::string_view::npos ||
               pattern.find("(?<!") != std::string_view::npos) {
        hint = "; look-around needs PCRE2: run `rg -P` through bash, or match without it";
    } else if (reason.contains("backreferences")) {
        hint = "; run `grep -nE` through bash";
    } else if (reason.find("group") != std::string_view::npos ||
               reason.find("parenthesis") != std::string_view::npos) {
        hint = "; to match a literal parenthesis, escape it: `\\(`, `\\)`";
    }
    return std::format("invalid regex `{}`: {}{}", pattern, reason, hint);
}

// rg's reason for a pattern it refused (its `error:` line), or nullopt for any other failure.
std::optional<std::string> rg_regex_error(const config::Said& said) {
    if (said.contains("is not allowed in a regex")) {
        return std::string("a match cannot cross a line break");
    }
    if (!said.contains("regex parse error")) {
        return std::nullopt;
    }
    const std::string_view err = said.shown();
    const auto at = err.find("\nerror: ");
    if (at == std::string_view::npos) {
        return std::string("rg could not parse it");
    }
    const auto line = err.substr(at + 8);
    return std::string(line.substr(0, line.find('\n')));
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
    for (auto& g : expand_glob(glob).value_or(std::vector<std::string>{})) {
        (negate ? negatives_ : positives_).push_back(std::move(g));
    }
}

bool GlobFilter::keep(std::string_view rel) const {
    const auto hit = [](std::string_view g, std::string_view path) {
        if (g.starts_with('/')) {
            return wildmatch(g.substr(1), path); // anchored at the root
        }
        return wildmatch(g, g.contains('/') ? path : path.substr(path.rfind('/') + 1));
    };
    // What excludes a directory excludes all that is below it, and `!out/` nothing but directories.
    const auto excluded = [&](std::string_view g) {
        const bool dirs_only = g.ends_with('/');
        g.remove_suffix(dirs_only ? 1 : 0);
        for (auto slash = rel.find('/'); slash != std::string_view::npos;
             slash = rel.find('/', slash + 1)) {
            if (hit(g, rel.substr(0, slash))) {
                return true;
            }
        }
        return !dirs_only && hit(g, rel);
    };
    return std::ranges::none_of(negatives_, excluded) &&
           (positives_.empty() ||
            std::ranges::any_of(positives_, [&](const auto& g) { return hit(g, rel); }));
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
                         std::function<bool(std::string_view path)> keep,
                         const config::Scrubber* known)
    : max_(max == 0 ? std::numeric_limits<std::size_t>::max() : max)
    , context_(std::max(context, 0))
    , keep_(std::move(keep))
    , known_(known) {
}

bool RgCollector::feed(std::string_view chunk) {
    while (!chunk.empty()) {
        const auto nl = chunk.find('\n');
        const auto part = chunk.substr(0, nl);
        if (!too_long_ && partial_.size() + part.size() > kMaxJsonLine) {
            too_long_ = true;
            std::string().swap(partial_);
            if (!keep_ || keep_(current_)) {
                notes_.push_back(std::format("a matching line of {} is not shown: with its matches "
                                             "it is over {} MiB",
                                             quoted_name(current_),
                                             kMaxJsonLine / (1024UZ * 1024)));
            }
        }
        if (nl == std::string_view::npos) {
            if (!too_long_) {
                partial_ += part;
            }
            return true;
        }
        const bool whole = !std::exchange(too_long_, false);
        bool go_on = true;
        if (whole && partial_.empty()) {
            go_on = line(part);
        } else if (whole) {
            partial_ += part;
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
    if (t == "begin") {
        current_ = path;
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
    files_.back().lines.push_back(HitLine{
        .number = number,
        .text = clip(text_of(d.if_contains("lines")), match ? first_match_at(d) : 0, known_),
        .match = match});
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
    out.notes = std::move(notes_);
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

namespace {

// What the search of one file came to.
struct Searched {
    enum class What : std::uint8_t { done, big, binary, unreadable, too_complex };
    What what = What::done;
    std::vector<HitLine> lines{};
    std::size_t matches = 0;
    bool more = false;     // a match past the budget
    bool too_long = false; // a line was left out for its length
};

// A regular file of at most `most` bytes whole, in one read(2) (procfs says its files hold nothing:
// those until they end). A file truncated meanwhile gives short data, never a fault inside the
// regex engine.
Searched::What load(const std::filesystem::path& p, std::size_t most, std::string& out) {
    const auto limit = most + 1;
    const UniqueFd fd(::open(p.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    struct stat st{};
    if (!fd || ::fstat(fd.get(), &st) != 0) {
        return Searched::What::unreadable;
    }
    const auto size = static_cast<std::size_t>(std::max<off_t>(st.st_size, 0));
    for (auto room = std::max(size + 1, 4096UZ); size < limit; room = std::min(2 * room, limit)) {
        const auto had = out.size();
        ssize_t n = 0;
        out.resize_and_overwrite(room, [&](char* data, std::size_t) {
            do {
                n = ::read(fd.get(), data + had, room - had);
            } while (n < 0 && errno == EINTR);
            return had + static_cast<std::size_t>(std::max<ssize_t>(n, 0));
        });
        if (n < 0) {
            return Searched::What::unreadable;
        }
        if (n == 0 || (size > 0 && out.size() < room)) {
            return Searched::What::done;
        }
        if (out.size() >= limit) {
            break;
        }
    }
    return Searched::What::big;
}

Searched search_file(const std::filesystem::path& p,
                     const Matcher& matcher,
                     int context,
                     std::size_t budget,
                     std::size_t most = kMaxFileBytes) {
    std::string content;
    Searched out{.what = load(p, most, content)};
    if (out.what != Searched::What::done) {
        return out;
    }
    if (looks_binary(content)) {
        out.what = Searched::What::binary;
        return out;
    }
    FileHits hits;
    try {
        // As rg: the first line starts behind a BOM, where `^` finds it.
        const std::string_view text = content;
        const auto start = text.starts_with(kUtf8Bom) ? kUtf8Bom.size() : 0;
        out.matches =
            search_text(text.substr(start), matcher, context, hits, budget, out.more, out.too_long);
    } catch (const std::runtime_error&) {
        out.what = Searched::What::too_complex; // Boost.Regex's own backtracking limit tripped
    }
    out.lines = std::move(hits.lines);
    return out;
}

std::expected<Matcher, std::string> matcher_of(const GrepQuery& q) {
    if (auto guard = check_regex(q.pattern); !guard) {
        return std::unexpected(guard.error());
    }
    if (spans_lines(q.pattern)) {
        return std::unexpected(bad_regex(q.pattern, "a match cannot cross a line break"));
    }
    if (refers_back(q.pattern)) { // as rg: two characters may look the same to this engine
        return std::unexpected(bad_regex(q.pattern, "backreferences are not supported"));
    }
    Matcher out;
    out.known = q.known;
    const auto pattern = with_quotes_as_text(q.pattern);
    const auto flags = static_cast<boost::regex::flag_type>(
        boost::regex::perl | (q.case_insensitive ? boost::regex::icase : 0));
    try {
        out.re.assign(pattern, flags);
        out.alphabet = Alphabet::of(pattern, q.case_insensitive);
        if (out.alphabet) {
            out.narrow_re.assign(out.alphabet->pattern(), flags);
        }
        if (out.alphabet && !is_ascii(pattern)) {
            out.re = out.narrow_re; // `é?` finds a line of ASCII too: a character, not a byte
        }
    } catch (const boost::regex_error& err) {
        const std::string_view what = err.what();
        const auto reason = what.substr(0, what.find(".  ")); // without the echoed pattern
        return std::unexpected(bad_regex(q.pattern, reason));
    }
    if (!q.case_insensitive) {
        out.only_literal = !pattern.empty() && is_literal(pattern);
        out.literal = out.only_literal ? pattern : required_literal(pattern);
    }
    if (!out.alphabet && (q.case_insensitive || !exact_in_bytes(pattern))) {
        return std::unexpected(bad_regex(q.pattern, kTooManyOwn));
    }
    return out;
}

} // namespace

std::expected<GrepFindings, std::string> grep_fallback(const GrepQuery& q) {
    if (auto globs = expand_glob(q.glob); !globs) {
        return std::unexpected(globs.error());
    }
    const auto matcher = matcher_of(q); // once per call, before any file is read
    if (!matcher) {
        return std::unexpected(matcher.error());
    }
    GrepFindings out;
    out.context = q.context > 0;
    out.context_lines = q.context;
    std::size_t unreadable = 0;
    FirstFew big;
    bool too_complex = false;
    const GlobFilter filter(q.glob);
    const auto max = q.max == 0 ? std::numeric_limits<std::size_t>::max() : q.max;
    auto budget = max;
    std::error_code ec;
    const bool one_file = std::filesystem::is_regular_file(q.root, ec);
    // One file's part of the result, in the files' order; false: the search is over.
    const auto take = [&](const std::filesystem::path& p, Searched found) {
        if (found.matches > budget && budget < max) {
            found = search_file(p, *matcher, q.context, budget); // cut where max falls
        }
        switch (found.what) {
        case Searched::What::done:
            break;
        case Searched::What::big:
            if (one_file) {
                out.notes.push_back(std::format("{} is over {} MiB: not searched (bash: `grep -n`)",
                                                display_path(p, q.cwd),
                                                kMaxNamedBytes >> 20U));
            } else {
                big.add(display_path(p, q.cwd));
            }
            break;
        case Searched::What::binary:
            if (one_file) {
                out.notes.push_back(binary_note(display_path(p, q.cwd)));
            }
            break;
        case Searched::What::unreadable:
            ++unreadable;
            break;
        case Searched::What::too_complex:
            too_complex = true;
            return false;
        }
        if (found.too_long) { // only in a file that was named: no other is as big as such a line
            out.notes.push_back(std::format("{} has lines over {} MiB with characters outside "
                                            "ASCII: those not searched (bash: `grep -n`)",
                                            display_path(p, q.cwd),
                                            kMaxFileBytes >> 20U));
        }
        budget -= std::min(budget, found.matches);
        out.more = found.more;
        if (!found.lines.empty()) {
            out.files.push_back(
                FileHits{.path = display_path(p, q.cwd), .lines = std::move(found.lines)});
        }
        return !out.more && !q.stop.stop_requested();
    };
    if (one_file) {
        // An explicitly named file is searched whatever the glob says (as rg does).
        (void)take(q.root, search_file(q.root, *matcher, q.context, max, kMaxNamedBytes));
    } else {
        const PrefixGate gate(filter.narrowing().prefixes);
        WalkOptions options{
            .root = q.root,
            .skip = {q.scratch},
            .rules = q.rules,
            .ignore_base = q.cwd,
            .tracked = q.tracked,
            .keep =
                [&filter](std::string_view rel) { return filter.keep(rel) && !named_binary(rel); },
            // The files are read and searched side by side. The first past max is only known in
            // their order: each keeps what the whole call may show, and take() cuts.
            .prepare = [&](const WalkEntry& e) -> std::shared_ptr<void> {
                return std::make_shared<Searched>(search_file(e.path(), *matcher, q.context, max));
            },
            .pool = q.pool,
            .stop = q.stop};
        options.enter = gate;
        const auto stats = walk(options, [&](const WalkEntry& e) {
            const auto found = std::static_pointer_cast<Searched>(e.prepared);
            // Without an answer it could not be read: the walk has counted it.
            return !found || take(e.path(), std::move(*found));
        });
        unreadable += stats.unreadable;
        if (const auto note = pruned_note(stats.pruned); !note.empty() && !out.more) {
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
    if (big.count > 0 && !out.more) { // a result cut by max is partial, and says that alone
        out.notes.push_back(big_note(big));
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
        std::vector<LineHit> hits;
        std::uint64_t number = 1;
        std::size_t begin = 0;
        for (; at != end; ++at) {
            if (kept == max) {
                out.more = true;
                break;
            }
            for (; number < at->line && begin < text->size(); ++number) {
                begin = std::min(text->find('\n', begin), text->size()) + 1;
            }
            // Shorter by now, or the line of the site before: `f() {} f() {}` defines f twice.
            if (begin < text->size() && (hits.empty() || hits.back().number != number)) {
                hits.push_back({.number = number, .begin = begin, .at = 0});
                ++kept;
            }
        }
        FileHits fh{.path = display_path(path, q.cwd), .lines = {}};
        add_hits(*text, hits, q.context, q.known, fh);
        if (!fh.lines.empty()) {
            out.files.push_back(std::move(fh));
        }
    }
    return out;
}

std::string render_grep(GrepFindings findings, std::size_t max, std::string_view next_call) {
    // Directory by directory, as both engines search when max cuts them: `a/b` before `a.txt`.
    std::ranges::sort(
        findings.files, {}, [](const FileHits& f) { return std::filesystem::path(f.path); });
    std::size_t total = 0;
    for (auto& f : findings.files) {
        std::ranges::sort(f.lines, {}, &HitLine::number);
        total += static_cast<std::size_t>(std::ranges::count_if(f.lines, &HitLine::match));
    }
    std::string out;
    std::size_t shown = 0;
    std::string first_quoted;
    std::string path;
    for (const auto& f : findings.files) {
        if (shown >= max) {
            break;
        }
        path = quoted_name(f.path);
        if (first_quoted.empty() && path.starts_with('"')) {
            first_quoted = path;
        }
        out += std::format("{}{}\n", out.empty() ? "" : "\n", path);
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
            out += std::format("{}{}{}\n", line.number, as_match ? ':' : '-', line.text);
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
        out += std::format("\n{}+ matches: the first {} in path order are shown, nothing after {}; "
                           "narrow the pattern or raise max{}{}\n",
                           shown,
                           shown,
                           path,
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

// rg is killed after this long without output or work (no wall-clock limit: a big tree may take
// long).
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
    search::FirstFew pruned;
    search::FirstFew big;
    bool rg_differs = false; // rg takes a line of an ignore file otherwise than git
    bool nested = false;     // WalkStats::nested
};

LeftOut left_out_by_rg(const search::GrepQuery& q,
                       const boost::asio::any_io_executor& pool,
                       const std::stop_token& stop) {
    const search::GlobFilter filter(q.glob);
    search::WalkOptions options{.root = q.root,
                                .skip = {q.scratch},
                                .rules = q.rules,
                                .ignore_base = q.cwd,
                                .tracked = q.tracked,
                                .keep =
                                    [&filter](std::string_view rel) {
                                        return filter.keep(rel) && !search::named_binary(rel);
                                    },
                                .over = search::kMaxFileBytes,
                                .pool = pool,
                                .stop = stop};
    options.enter = search::PrefixGate(filter.narrowing().prefixes);
    LeftOut out;
    auto stats = search::walk(options, [&out, &q](const search::WalkEntry& e) {
        out.big.add(search::display_path(e.path(), q.cwd));
        return true;
    });
    out.pruned = std::move(stats.pruned);
    out.rg_differs = stats.rg_differs;
    out.nested = stats.nested;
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
    return q.rules != search::Rules::all ||
           !search::root_ignored(search::WalkOptions{.root = root, .ignore_base = q.cwd});
}

// The first thing rg says went wrong, empty when nothing did. A line of an ignore file that it
// cannot parse (`foo/[a-`) is nothing: git skips it without a word, and rg ends with 2 for it.
std::string_view rg_error(std::string_view err) {
    for (const auto line : std::views::split(err, '\n')) {
        const std::string_view said(line);
        if (!said.empty() && !said.contains(": error parsing glob '")) {
            return said;
        }
    }
    return {};
}

// One run of rg, streamed into findings, at most `max` matches of them; `keep` judges each path it
// reports. `cut` hears of a result that is not whole.
asio::awaitable<std::expected<search::GrepFindings, std::string>>
rg_findings(const std::vector<std::string>& argv,
            const search::GrepQuery& q,
            std::size_t max,
            const std::function<bool(std::string_view)>& keep,
            const Ctx& ctx,
            std::stop_source& cut) {
    search::RgCollector collector(
        max,
        q.context,
        [&keep, last = std::string(), kept = false](std::string_view path) mutable {
            if (path != last) {
                last = path;
                kept = keep(path);
            }
            return kept;
        },
        q.known);
    SpawnSpec spec{.argv = argv,
                   .cwd = q.cwd,
                   .env = child_environment({.strip = ctx.services.secret_env, .set = {}}),
                   .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}};
    auto run = co_await stream_command(
        std::move(spec),
        q.known,
        // by reference: the stream ends before this frame does
        [&collector](std::string_view chunk) { return collector.feed(chunk); },
        kRgSilence);
    if (!run) {
        cut.request_stop();
        co_return std::unexpected(
            std::format("grep: {}; narrow the path or the pattern", run.error()));
    }
    auto findings = std::move(collector).finish();
    if (findings.more) {
        cut.request_stop();
    }
    if (!run->stopped && run->exit_code >= 2) {
        if (auto reason = search::rg_regex_error(run->err)) {
            co_return std::unexpected(search::bad_regex(q.pattern, *reason));
        }
        const std::string_view said = run->err.shown();
        const auto error = said.empty() ? std::string_view("it gave no reason") : rg_error(said);
        if (findings.files.empty() && !error.empty()) {
            co_return std::unexpected(std::format("rg failed: {}", error));
        }
        if (!error.empty()) {
            findings.notes.push_back(std::format("rg reported errors: {}", error));
        }
    }
    co_return findings;
}

asio::awaitable<std::expected<search::GrepFindings, std::string>>
by_walk(const search::GrepQuery& q, const Ctx& ctx) {
    co_return co_await offload(ctx.services.blocking, [&q, &ctx](std::stop_token stop) {
        auto own = q;
        own.pool = ctx.services.blocking;
        own.stop = std::move(stop);
        return search::grep_fallback(own);
    });
}

bool any_of_files(const std::filesystem::path& dir, std::span<const char* const> names) {
    return std::ranges::any_of(names, [&dir](const char* name) {
        std::error_code ec;
        return std::filesystem::exists(dir / name, ec);
    });
}

// Whether rg goes by other ignore files above `root` than the walk does. In a repository (its top)
// rg reads `.ignore` and `.rgignore` up to `/`, the walk none above the top. Outside one rg is told
// of no file above its roots but the cwd's .gitignore (one it is given it reads as lying in the
// cwd, where `/gen` is another file); the walk goes by all of them from the cwd on.
bool rg_differs_above(const std::filesystem::path& root,
                      const std::filesystem::path& cwd,
                      const std::filesystem::path& top) {
    const auto all = search::ignore_files();
    const auto over_git = all.subspan(1);
    if (!top.empty()) {
        for (auto dir = top; dir != dir.root_path();) {
            dir = dir.parent_path();
            if (any_of_files(dir, over_git)) {
                return true;
            }
        }
        return false;
    }
    if (root == cwd || !search::within(root, cwd)) {
        return false;
    }
    for (auto dir = root.parent_path(); dir != cwd; dir = dir.parent_path()) {
        if (any_of_files(dir, all)) {
            return true;
        }
    }
    return any_of_files(cwd, over_git);
}

asio::awaitable<std::expected<search::GrepFindings, std::string>>
grep_rg(const search::GrepQuery& q, const std::filesystem::path& rg, const Ctx& ctx) {
    std::vector<std::string> argv{rg.string(),
                                  "--json",
                                  "--no-config",
                                  "--hidden",
                                  "--no-ignore-global", // of this machine alone: 15 § 3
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
    const auto top = search::enclosing_repo(q.root);
    // Told so, rg knows no repository at all: the rules around a nested one reach into it.
    const bool no_repo = q.rules == search::Rules::own || top.empty();
    if (q.rules == search::Rules::none) {
        argv.emplace_back("--no-ignore");
    } else if (no_repo) {
        // Outside a repository rg goes by every .gitignore up to `/`; the walk by those from the
        // cwd on. The cwd's own is named: the paths rg is given may lie below it (a glob's too).
        argv.emplace_back("--no-require-git");
        argv.emplace_back("--no-ignore-parent");
        std::error_code ec;
        if (q.rules == search::Rules::all && search::within(q.root, q.cwd) &&
            std::filesystem::exists(q.cwd / ".gitignore", ec)) {
            argv.emplace_back("--ignore-file");
            argv.emplace_back(".gitignore");
        }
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
    if (one_file && search::holds_binary(q.root)) {
        search::GrepFindings none;
        none.notes.push_back(search::binary_note(search::display_path(q.root, q.cwd)));
        co_return none;
    }
    // rg drops a file with a NUL anywhere in it (a log cut short, a dump) without a word. Read as
    // text (`-a`) it is searched, as the fallback does; what git calls binary is left out by its
    // name here, so rg never reads it (a type: a glob would drop directories too), else by its
    // first bytes in `keep`.
    argv.emplace_back("-a");
    if (!one_file) {
        std::string names;
        for (const auto ext : search::kBinaryExtensions) {
            names += std::format("{}{}", names.empty() ? "" : ",", ext);
        }
        argv.emplace_back("--type-add");
        argv.push_back(std::format("lolbinary:*.{{{}}}", names));
        argv.emplace_back("--type-not");
        argv.emplace_back("lolbinary");
    }
    // A positive rg --glob overrides .gitignore (it whitelists ignored files), so a positive glob
    // is pushed down as search paths (its literal prefixes) and an rg type (its basename
    // patterns: types never override ignores), and keep() filters the stream exactly.
    const search::GlobFilter filter(q.glob);
    const bool positive_glob = !q.glob.empty() && !q.glob.starts_with('!');
    // An exclusion goes to rg too, so it never reads those files, where rg takes it as `keep` does:
    // rg matches a glob with a `/` from the cwd, lol from the search root.
    if (!q.glob.empty() && !positive_glob &&
        (q.root == q.cwd || q.glob.find('/') == std::string::npos)) {
        // One each: rg refuses a group in a group.
        for (const auto& g : search::expand_glob(std::string_view(q.glob).substr(1))
                                 .value_or(std::vector<std::string>{})) {
            argv.emplace_back("--glob");
            argv.push_back("!" + g);
        }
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
    if (!one_file && q.rules == search::Rules::all &&
        std::ranges::any_of(roots,
                            [&](const auto& root) { return rg_differs_above(root, q.cwd, top); })) {
        if (roots.size() > 1 || roots.front() != top) {
            co_return co_await by_walk(q, ctx);
        }
        argv.emplace_back("--no-ignore-parent"); // searched from its top, the repo has no others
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
    // lol's scratch and its state (a dotfiles repo at $HOME holds ~/.lol, or the file a linked
    // config.toml names) are dropped from rg's results by path, as walk() skips them: no glob
    // syntax is involved, so no path spelling escapes it.
    std::vector<std::filesystem::path> off_limits{q.scratch.lexically_normal()};
    std::ranges::move(search::lol_state_dirs(), std::back_inserter(off_limits));
    std::ranges::move(search::lol_state_files(), std::back_inserter(off_limits));
    // Judged once per file: rg reports a file's lines together.
    const std::function<bool(std::string_view)> keep = [&](std::string_view path) {
        if (one_file) {
            return true; // a named file is searched whatever the glob
        }
        const auto abs = (q.cwd / path).lexically_normal();
        const auto rel = abs.lexically_relative(q.root);
        std::error_code real_ec; // the root may be a link, and the glob may name one
        const auto real = std::filesystem::weakly_canonical(abs, real_ec);
        if (std::ranges::any_of(off_limits, [&](const std::filesystem::path& dir) {
                return search::within(abs, dir) || search::within(real, dir);
            })) {
            return false;
        }
        // by name again: rg's type takes `.png`, not `.PNG`
        return filter.keep(rel.generic_string()) && !search::named_binary(path) &&
               !search::holds_binary(abs);
    };
    std::stop_source cut;
    if (one_file) { // searched whatever its size, and nothing beside it is left out
        co_return co_await rg_findings(argv, q, q.max, keep, ctx, cut);
    }
    // rg's threads finish in any order, so a run stopped at max keeps a random part of the matches.
    // Most searches have few more than max: this many more are taken, and the first in path order
    // are shown. The walk for what rg leaves out runs beside it, and ends with a cut result.
    constexpr std::size_t kSpare = 2000;
    const auto& pool = ctx.services.blocking;
    auto walk = offload(pool, [&q, &pool, &cut](const std::stop_token& stop) {
        const std::stop_callback cancelled(stop, [&cut] { cut.request_stop(); });
        return left_out_by_rg(q, pool, cut.get_token());
    });
    using namespace asio::experimental::awaitable_operators;
    auto awaited =
        co_await (rg_findings(argv, q, q.max + kSpare, keep, ctx, cut) && std::move(walk));
    auto& [findings, left] = awaited;
    if (left.rg_differs || (left.nested && no_repo)) {
        co_return co_await by_walk(q, ctx); // git's way
    }
    if (findings && findings->more) {
        // Far more: again in path order, on one thread and stopped at max, which is soon there.
        const std::vector<std::string> sorted{"--sort", "path"};
        argv.insert(argv.begin() + 1, sorted.begin(), sorted.end());
        findings = co_await rg_findings(argv, q, q.max, keep, ctx, cut);
    }
    if (!findings) {
        co_return std::unexpected(std::move(findings.error()));
    }
    // A result cut by max is partial and says so: not also what it left out (the fallback stops
    // its walk there too).
    std::size_t matches = 0;
    for (const auto& f : findings->files) {
        matches +=
            static_cast<std::size_t>(std::ranges::count_if(f.lines, &search::HitLine::match));
    }
    if (findings->more || matches > q.max) {
        co_return std::move(*findings);
    }
    if (const auto note = search::pruned_note(left.pruned); !note.empty()) {
        findings->notes.push_back(note);
    }
    if (left.big.count > 0) {
        findings->notes.push_back(search::big_note(left.big));
    }
    co_return std::move(*findings);
}

asio::awaitable<std::expected<search::GrepFindings, std::string>>
run_search(const search::GrepQuery& q, const Ctx& ctx) {
    if (const auto rg = find_program("rg"); !rg.empty()) {
        co_return co_await grep_rg(q, rg, ctx);
    }
    co_return co_await by_walk(q, ctx);
}

// The files with a match among those gitq::tracked_ignored: no search looks into them.
asio::awaitable<std::expected<search::FirstFew, std::string>>
hidden_matches(const search::GrepQuery& q, const Ctx& ctx) {
    std::error_code ec;
    if (!std::filesystem::is_directory(q.root, ec) || q.rules == search::Rules::none) {
        co_return search::FirstFew();
    }
    auto hidden = co_await gitq::tracked_ignored(q.root, ctx);
    if (!hidden) {
        co_return std::unexpected(std::move(hidden.error()));
    }
    std::erase_if(*hidden, [filter = search::GlobFilter(q.glob)](const std::string& rel) {
        return !filter.keep(rel) || search::named_binary(rel);
    });
    co_return co_await offload(ctx.services.blocking, [&](const std::stop_token& stop) {
        search::FirstFew out;
        auto one = q;
        one.max = 1;
        one.stop = stop;
        for (const auto& rel : *hidden) {
            if (stop.stop_requested()) {
                break;
            }
            one.root = q.root / rel;
            const auto found = search::grep_fallback(one);
            if (!found || !found->files.empty()) { // a pattern that only rg takes: it may have one
                out.add(search::quoted_name(search::display_path(one.root, q.cwd)));
            }
        }
        return out;
    });
}

// The repository the search root is in (a worktree worker's own checkout, not the main one);
// nullopt outside one.
asio::awaitable<std::expected<std::optional<std::filesystem::path>, std::string>>
repository_of(const search::GrepQuery& q, const Ctx& ctx) {
    std::error_code ec;
    const bool is_dir = std::filesystem::is_directory(q.root, ec);
    auto dir = is_dir ? q.root : q.root.parent_path();
    co_return co_await gitq::toplevel(std::move(dir), ctx);
}

// The symbol index of the tree the search runs in, brought up to date: in a repo, tracked files by
// blob id and changed or untracked ones by their bytes; outside one, every source file under the
// search root by its bytes. Each tree has its own index and cache file. Returns the index and the
// directory its paths are relative to.
struct Indexed {
    std::shared_ptr<symbols::Index> index;
    std::filesystem::path base;
};

asio::awaitable<std::expected<Indexed, std::string>> symbol_index(
    const search::GrepQuery& q, const std::optional<std::filesystem::path>& repo, const Ctx& ctx) {
    std::error_code ec;
    std::filesystem::path base =
        repo.value_or(std::filesystem::is_directory(q.root, ec) ? q.root : q.root.parent_path());
    std::optional<gitq::RepoFiles> files;
    if (repo) {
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
                    .rules = search::rules_for(base),
                    .keep =
                        [](std::string_view rel) { return symbols::language_of(rel).has_value(); },
                    .pool = pool,
                    .stop = stop},
                [&](const search::WalkEntry& e) {
                    sources.push_back(symbols::Source{.path = std::string(e.rel), .oid = {}});
                    return true;
                });
        }
        return index->refresh(base, sources, pool, stop);
    });
    co_return Indexed{.index = std::move(index), .base = std::move(base)};
}

struct Definitions {
    std::vector<search::Site> sites; // absolute, by path, line
    std::size_t namesakes = 0;       // left out: of the last name, and not known to be of `name`
};

// Where `name` is defined, inside the search root and the glob. `known`: by the graph, which tells
// `A.close` from `B.close`; this index falls back to every `close`.
Definitions definitions_of(const symbols::Index& index,
                           const std::filesystem::path& base,
                           const search::GrepQuery& q,
                           std::string_view name,
                           std::vector<search::Site> known) {
    const LookupScope scope(q);
    std::set<std::pair<std::filesystem::path, std::uint64_t>> have;
    for (const auto& site : known) {
        have.emplace(site.path, site.line);
    }
    const bool told = !known.empty() && ulsp::last_name(name) != name;
    Definitions out{.sites = std::move(known)};
    for (const auto& hit : index.find(name)) {
        search::Site site{.path = (base / hit.path).lexically_normal(), .line = hit.line};
        if (!scope.holds(site.path) || have.contains({site.path, site.line})) {
            continue;
        }
        if (told && !ulsp::names(name, hit.name)) {
            ++out.namesakes;
        } else {
            out.sites.push_back(std::move(site));
        }
    }
    std::ranges::sort(out.sites, [](const search::Site& a, const search::Site& b) {
        return std::tie(a.path, a.line) < std::tie(b.path, b.line);
    });
    return out;
}

// `text` as a regex that matches it as it is.
std::string escaped(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (std::string_view("\\^$.|?*+()[]{}").find(c) != std::string_view::npos) {
            out += '\\';
        }
        out += c;
    }
    return out;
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
    out += escaped(name);
    if (!name.empty()) {
        out += edge(name.back(), "(?:[^\\w]|$)");
    }
    return out;
}

// Whether a regex that found nothing reads like code pasted as it is: `main(int argc)`, `a[i]`,
// `$x`, with syntax in it and none of the forms only a regex has.
bool reads_like_text(std::string_view pattern) {
    if (pattern.find_first_of("()[]{}*+?$") == std::string_view::npos || pattern.starts_with('^') ||
        pattern.ends_with('$')) {
        return false;
    }
    constexpr std::array<std::string_view, 8> kOnlyRegex{
        "\\", ".*", ".+", "|", "[^", "(?", "[a-z", "[0-9"};
    return std::ranges::none_of(kOnlyRegex, [pattern](std::string_view form) {
        return pattern.find(form) != std::string_view::npos;
    });
}

// A search for `pattern` where this call looked.
std::string pattern_call(const Args& args, std::string_view pattern) {
    boost::json::object next{{"pattern", pattern}};
    for (const auto* kept : {"path", "glob"}) {
        if (args.contains(kept)) {
            next[kept] = args.at(kept);
        }
    }
    return "grep " + boost::json::serialize(next);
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

// The lines of `q`'s files that match `pattern`, as many as an answer out of the graph is held
// against.
asio::awaitable<std::expected<search::GrepFindings, std::string>>
all_lines_with(search::GrepQuery q, std::string pattern, const Ctx& ctx) {
    constexpr std::size_t kMostLines = 5'000;
    q.pattern = std::move(pattern);
    q.case_insensitive = false;
    q.context = 0;
    q.max = kMostLines;
    co_return co_await run_search(q, ctx);
}

asio::awaitable<ToolResult> symbol_lookup(
    search::GrepQuery q, const std::string& name, bool refs, const Args& args, const Ctx& ctx) {
    const auto repo = co_await repository_of(q, ctx);
    if (!repo) {
        co_return fail(repo.error());
    }
    std::vector<search::Site> known; // definitions, by the graph
    if (*repo) {                     // outside one it would index whatever lies there: a home too
        const std::filesystem::path& top = **repo;
        if (refs) {
            const GraphLookup what{
                .name = name,
                .max_given = args.contains("max"),
                .more_call = next_call(args, "refs", q.max),
                .words =
                    [&](std::string_view w) { return all_lines_with(q, word_pattern(w), ctx); },
                .words_call =
                    [&](std::string_view w) { return pattern_call(args, word_pattern(w)); }};
            if (auto told = co_await uses_in_graph(q, what, top, ctx)) {
                co_return std::move(*told);
            }
        } else {
            known = co_await definitions_in_graph(q, name, top, ctx);
        }
    }
    auto indexed = co_await symbol_index(q, *repo, ctx);
    if (!indexed) {
        co_return fail(indexed.error());
    }
    const auto& [index, base] = *indexed;
    const auto [defs, namesakes] = definitions_of(*index, base, q, name, std::move(known));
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
        if (namesakes > 0) {
            const auto last = ulsp::last_name(name);
            found.notes.push_back(std::format("{} more definition{} of `{}`, not known to be this "
                                              "one: grep {{\"def\":\"{}\"}}",
                                              namesakes,
                                              namesakes == 1 ? "" : "s",
                                              last,
                                              last));
        }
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
    q.known = ctx.services.known();
    if (args.contains("glob")) {
        q.glob = meant_glob(args.at("glob").as_string(), q.root, q.cwd, LeadingSlash::search_root);
    }
    if (args.contains("context")) {
        q.context = static_cast<int>(
            std::clamp<std::int64_t>(args.at("context").as_int64(), 0, kMaxContext));
    }
    q.case_insensitive = args.contains("case_insensitive") && args.at("case_insensitive").as_bool();
    if (auto globs = search::expand_glob(q.glob); !globs) {
        co_return fail(globs.error());
    }
    // Bounded whatever the call asks: every kept line is held until rendering (500 chars each).
    q.max = static_cast<std::size_t>(std::clamp<std::int64_t>(
        args.contains("max") ? args.at("max").as_int64() : kDefaultMax, 1, kMaxMax));
    std::error_code ec;
    const auto status = std::filesystem::status(q.root, ec);
    if (std::filesystem::exists(status) && !std::filesystem::is_directory(status) &&
        !std::filesystem::is_regular_file(status)) { // a FIFO would be waited on for ever
        co_return fail(std::format("{} is neither a file nor a directory",
                                   search::display_path(q.root, q.cwd)));
    }
    if (!std::filesystem::exists(status)) {
        const auto near = nearest_path(q.root, q.cwd);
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
        q.rules = search::rules_for(q.root, q.cwd);
    }
    if (!def.empty() || !refs.empty()) {
        co_return co_await symbol_lookup(
            std::move(q), def.empty() ? refs : def, !refs.empty(), args, ctx);
    }
    const auto pattern = q.pattern;
    auto found = co_await run_search(q, ctx);
    if (reads_like_text(pattern) && (!found || found->files.empty())) {
        // `main(int argc)` is a group to a regex: it matches `mainint argc`, and "no matches" read
        // as "never called".
        q.pattern = escaped(pattern);
        auto as_text = co_await run_search(q, ctx);
        if (as_text && !as_text->files.empty()) {
            as_text->notes.insert(
                as_text->notes.begin(),
                std::format("`{}` matches nothing as a regex; these hold it as text", pattern));
            found = std::move(as_text);
        }
    }
    if (!found) {
        co_return fail(found.error());
    }
    if (found->files.empty() && q.rules == search::Rules::all && !q.glob.empty() &&
        !q.glob.starts_with('!')) {
        for (const auto& p : search::GlobFilter(q.glob).narrowing().prefixes) {
            // "no matches" alone reads as "it was searched"
            if (!p.empty() && std::filesystem::is_directory(q.root / p, ec) &&
                search::rules_for(q.root / p, q.cwd) != search::Rules::all) {
                found->notes.push_back(
                    std::format("{} is not searched, .gitignore hides it: name it as the path",
                                search::display_path(q.root / p, q.cwd)));
            }
        }
    }
    if (found->files.empty()) {
        const auto hidden = co_await hidden_matches(q, ctx);
        if (!hidden) {
            co_return fail(hidden.error());
        }
        if (hidden->count > 0) {
            found->notes.push_back(std::format(
                "not searched, .gitignore hides it though git tracks it: {}; name it as the path",
                hidden->list()));
        }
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
            "reading files one by one. Gives `line:text` by file.",
        .schema = schema(kGrepSchema),
        .run = run_grep,
    };
}

} // namespace lol::tools
