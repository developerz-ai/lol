#include "lol/tools/near.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/walk.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <optional>
#include <ranges>
#include <system_error>
#include <tuple>
#include <utility>

namespace lol::tools {

namespace {

// Names longer than this are compared by their first kMaxChars: suggestions are for typos.
constexpr std::size_t kMaxChars = 128;
// A directory listed for a suggestion: at most this many entries are compared.
constexpr std::size_t kMaxEntries = 4096;

char fold(char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

// One starts the other (ignoring case), and the shorter has at least 3 characters: `walk` for
// `walk_test.cpp`, `Walker` for `Walk`.
bool shares_prefix(std::string_view a, std::string_view b) {
    const auto n = std::min(a.size(), b.size());
    constexpr std::size_t kMinPrefix = 3;
    if (n < kMinPrefix) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (fold(a[i]) != fold(b[i])) {
            return false;
        }
    }
    return true;
}

std::size_t budget_for(std::string_view want) {
    return std::max<std::size_t>(2, want.size() / 3);
}

} // namespace

std::optional<std::size_t>
near_distance(std::string_view a, std::string_view b, std::size_t limit) {
    a = a.substr(0, kMaxChars);
    b = b.substr(0, kMaxChars);
    const auto gap = a.size() > b.size() ? a.size() - b.size() : b.size() - a.size();
    if (gap > limit) {
        return std::nullopt;
    }
    // Three rows (the swap looks two back), fixed size: no heap.
    std::array<std::size_t, kMaxChars + 1> before{};
    std::array<std::size_t, kMaxChars + 1> prev{};
    std::array<std::size_t, kMaxChars + 1> cur{};
    for (std::size_t j = 0; j <= b.size(); ++j) {
        prev.at(j) = j;
    }
    for (std::size_t i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        std::size_t row_min = cur[0];
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t cost = fold(a[i - 1]) == fold(b[j - 1]) ? 0 : 1;
            auto best = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
            if (i > 1 && j > 1 && fold(a[i - 1]) == fold(b[j - 2]) &&
                fold(a[i - 2]) == fold(b[j - 1])) {
                best = std::min(best, before[j - 2] + 1);
            }
            cur[j] = best;
            row_min = std::min(row_min, best);
        }
        if (row_min > limit) {
            return std::nullopt;
        }
        before = prev;
        prev = cur;
    }
    return prev[b.size()] <= limit ? std::optional(prev[b.size()]) : std::nullopt;
}

std::vector<std::string>
nearest(std::string_view want, std::span<const std::string> candidates, std::size_t n) {
    struct Scored {
        std::size_t distance;
        const std::string* name;
    };

    const auto limit = budget_for(want);
    std::vector<Scored> scored;
    for (const auto& c : candidates) {
        if (c == want) {
            continue;
        }
        if (const auto d = near_distance(want, c, limit)) {
            scored.push_back(Scored{.distance = *d, .name = &c});
        } else if (shares_prefix(want, c)) {
            scored.push_back(Scored{.distance = limit + 1, .name = &c}); // after every typo fix
        }
    }
    const auto order = [](const Scored& x, const Scored& y) {
        return std::tuple(x.distance, x.name->size(), *x.name) <
               std::tuple(y.distance, y.name->size(), *y.name);
    };
    const auto keep = std::min(n, scored.size());
    std::ranges::partial_sort(scored, scored.begin() + static_cast<std::ptrdiff_t>(keep), order);
    std::vector<std::string> out;
    out.reserve(keep);
    for (std::size_t i = 0; i < keep; ++i) {
        out.push_back(*scored[i].name);
    }
    out.erase(std::ranges::unique(out).begin(), out.end());
    return out;
}

std::optional<std::filesystem::path> nearest_path(const std::filesystem::path& missing,
                                                  const std::filesystem::path& cwd) {
    const auto path = missing.lexically_normal();
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        return std::nullopt;
    }
    const auto below = path.lexically_relative(cwd);
    const auto rel = below.empty() || *below.begin() == ".." ? path.relative_path() : below;
    for (auto dir = cwd; !dir.empty(); dir = dir.parent_path()) {
        if (auto there = dir / rel; std::filesystem::exists(there, ec)) {
            return there;
        }
        if (dir == dir.root_path()) {
            break;
        }
    }
    auto base = path;
    while (!base.empty() && !std::filesystem::exists(base, ec)) {
        if (base == base.parent_path()) {
            return std::nullopt;
        }
        base = base.parent_path();
    }
    if (base.empty()) {
        return std::nullopt;
    }
    auto out = base;
    for (const auto& part : path.lexically_relative(base)) {
        if (std::filesystem::exists(out / part, ec)) {
            out /= part; // this component is right; a later one is the typo
            continue;
        }
        std::vector<std::string> names;
        for (std::filesystem::directory_iterator it(out, ec), end; !ec && it != end;
             it.increment(ec)) {
            names.push_back(it->path().filename().string());
            if (names.size() == kMaxEntries) {
                break;
            }
        }
        const auto hit = nearest(part.string(), names, 1);
        if (hit.empty()) {
            return std::nullopt;
        }
        out /= hit.front();
    }
    return out;
}

namespace {

// `*.ts, src/a.cpp` as `{*.ts,src/a.cpp}`: a comma separates where a glob or a file stands on
// each side of it, and is part of the name in `report, final.txt`.
std::optional<std::string> comma_list(std::string_view body) {
    std::string out;
    for (const auto each : std::views::split(body, ',')) {
        std::string_view part(each);
        part.remove_prefix(std::min(part.find_first_not_of(' '), part.size()));
        part = part.substr(0, part.find_last_not_of(' ') + 1);
        if (part.find_first_of("*?[/.") == std::string_view::npos) {
            return std::nullopt;
        }
        out += std::format("{}{}", out.empty() ? "" : ",", part);
    }
    return std::format("{{{}}}", out);
}

// `./src//*.c` as `src/*.c`: no path a search meets has such segments, so with them the glob
// matched nothing. Not `..`: of `link/..` the letters do not say where it is.
std::string without_dots(std::string_view glob) {
    std::string out(glob.starts_with('/') ? "/" : "");
    for (const auto each : std::views::split(glob, '/')) {
        if (const std::string_view segment(each); !segment.empty() && segment != ".") {
            out.append(segment).append("/");
        }
    }
    if (out.size() > 1 && !glob.ends_with('/')) {
        out.pop_back();
    }
    return out;
}

// grep matches its glob with paths from `root` down, and none of them has a `..`: where the file
// system leads to with it, from there. One that leads out of `root`, or nowhere, matches no file as
// it is.
std::string without_parents(const std::string& glob, const std::filesystem::path& root) {
    auto split = search::split_glob(glob);
    if (split.rest == "..") {
        split.prefix += "/..";
        split.rest.clear();
    }
    if (!std::format("/{}/", split.prefix).contains("/../")) {
        return glob;
    }
    const auto top = resolve_dirs(root);
    const auto dir = resolve_dirs(root / std::filesystem::path(split.prefix).relative_path());
    if (!top || !dir) {
        return glob;
    }
    const auto below = dir->lexically_relative(*top).generic_string() + "/";
    if (below.starts_with("../") || below.find_first_of("*?[{\\") != std::string::npos) {
        return glob;
    }
    return std::format("/{}{}", below == "./" ? "" : below, split.rest.empty() ? "**" : split.rest);
}

// `text` with a backslash before each of `chars`.
std::string escaped(std::string_view text, std::string_view chars) {
    std::string out;
    for (const char c : text) {
        out.append(chars.contains(c) ? 1 : 0, '\\').push_back(c);
    }
    return out;
}

// `app/[slug]/*.tsx` where `app/[slug]` exists: its name, no class of four letters. Asked of the
// disk once for each segment that may be either, up to the first wildcard; any other glob costs
// nothing. `below`: the path from `root` starts there in `glob`.
struct Named {
    std::string glob;
    bool whole = true; // all of it is the name of one path, there or not
};

Named with_names(std::string_view glob, const std::filesystem::path& root, std::size_t below) {
    Named out;
    for (std::size_t from = 0; from <= glob.size();) {
        const auto end = std::min(glob.find('/', from), glob.size());
        const auto segment = glob.substr(from, end - from);
        const bool group = segment.contains('{') && segment.contains('}') && !segment.contains(',');
        std::error_code ec;
        const bool name = out.whole && (segment.contains('[') || group) &&
                          std::filesystem::exists(root / glob.substr(below, end - below), ec);
        out.glob += from == 0 ? "" : "/";
        out.glob += name ? escaped(segment, "*?[]{}\\") : std::string(segment);
        out.whole = out.whole && (name || segment.find_first_of("*?[{\\") == std::string::npos);
        from = end + 1;
    }
    return out;
}

// Behind a wildcard nobody can tell whether `[slug]` is a name or a class: the glob is for both.
// `any_depth`: one without a `/` has all directories before it.
std::string either_way(const std::string& glob, bool any_depth) {
    std::string named;
    bool wild = any_depth && !glob.contains('/');
    for (const auto each : std::views::split(glob, '/')) {
        const std::string_view segment(each);
        const bool name = segment.find_first_of("*?\\") == std::string_view::npos;
        named += wild && name ? escaped(segment, "[]") : std::string(segment);
        named += '/';
        wild = wild || segment.find_first_of("*?[{") != std::string_view::npos;
    }
    named.resize(glob.empty() ? 0 : named.size() - 1);
    return named == glob ? glob : std::format("{{{},{}}}", glob, named);
}

// meant_glob() of a glob without its `!`, or of one alternative of it.
std::string meant_one(std::string_view glob,
                      const std::filesystem::path& root,
                      const std::filesystem::path& cwd,
                      LeadingSlash slash) {
    const bool from_root = slash == LeadingSlash::search_root;
    const auto first_slash = glob.find('/');
    auto body = without_dots(glob);
    if (body.empty() && !glob.empty()) {
        return "**"; // `.`: all that is in it
    }
    if (from_root && body.starts_with(root.generic_string() + "/")) {
        body.erase(0, root.generic_string().size()); // absolute, and below the root: from there
    }
    std::error_code ec;
    const auto under = root.lexically_relative(cwd).generic_string();
    if (!under.empty() && under != "." && !under.starts_with("..") &&
        body.starts_with(under + "/") && !std::filesystem::exists(root / under, ec)) {
        body.erase(0, under.size() + 1);
    }
    if (from_root) {
        body = without_parents(body, root);
    }
    // `root / body` is `body` itself where that is absolute.
    const std::size_t below = from_root && body.starts_with('/') ? 1 : 0;
    auto named = with_names(body, root, below);
    if (named.whole) {
        while (named.glob.ends_with('/')) {
            named.glob.pop_back();
        }
        if (!named.glob.empty() && std::filesystem::is_directory(root / body.substr(below), ec)) {
            named.glob += "/**";
        }
    }
    body = std::move(named.glob);
    // `./*.c`, or `src/*.c` with src as the root, is of one directory; to grep `*.c` is of any. A
    // slash at the end alone says nothing of where (`build/`).
    if (from_root && first_slash < glob.size() - 1 && !body.empty() && !body.contains('/')) {
        body.insert(0, "/");
    }
    return body;
}

// meant_glob() of a glob without its `!`.
std::string meant_list(std::string body,
                       const std::filesystem::path& root,
                       const std::filesystem::path& cwd,
                       LeadingSlash slash) {
    std::error_code ec;
    if (body.find('{') == std::string::npos && body.find(',') != std::string::npos &&
        !std::filesystem::exists(root / body, ec)) {
        if (auto list = comma_list(body)) {
            body = std::move(*list);
        }
    }
    body = meant_one(body, root, cwd, slash);
    if (body.find('{') == std::string::npos) {
        return body;
    }
    // Of `{./src/*.c,docs}` each alternative is a glob of its own.
    const auto each = search::expand_glob(body);
    if (!each || each->size() < 2) {
        return body; // too many, which the tool says, or a name with one
    }
    std::string list;
    bool other = false;
    for (const auto& one : *each) {
        const auto meant = meant_one(one, root, cwd, slash);
        other = other || meant != one;
        if (meant.contains(',')) { // it would be two in a list
            return body;
        }
        list += std::format("{}{}", list.empty() ? "" : ",", meant);
    }
    return other ? std::format("{{{}}}", list) : body;
}

} // namespace

std::string meant_glob(std::string_view glob,
                       const std::filesystem::path& root,
                       const std::filesystem::path& cwd,
                       LeadingSlash slash) {
    const auto sign = glob.substr(0, glob.starts_with('!') ? 1 : 0);
    const auto body = meant_list(std::string(glob.substr(sign.size())), root, cwd, slash);
    return std::format("{}{}", sign, either_way(body, slash == LeadingSlash::search_root));
}

std::string shown_glob(std::string_view sent, std::string_view meant) {
    return std::string(meant.contains('\\') ? sent : meant);
}

} // namespace lol::tools
