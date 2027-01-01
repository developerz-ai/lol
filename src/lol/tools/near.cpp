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
    if (body.find_first_of("*?[{\\") == std::string::npos) {
        while (body.ends_with('/')) {
            body.pop_back();
        }
        // `root / body` is `body` itself where that is absolute.
        const auto dir = root / body.substr(from_root && body.starts_with('/') ? 1 : 0);
        if (!body.empty() && std::filesystem::is_directory(dir, ec)) {
            body += "/**";
        }
    }
    // `./*.c`, or `src/*.c` with src as the root, is of one directory; to grep `*.c` is of any. A
    // slash at the end alone says nothing of where (`build/`).
    if (from_root && first_slash < glob.size() - 1 && !body.empty() && !body.contains('/')) {
        body.insert(0, "/");
    }
    return body;
}

} // namespace

std::string meant_glob(std::string_view glob,
                       const std::filesystem::path& root,
                       const std::filesystem::path& cwd,
                       LeadingSlash slash) {
    const std::string_view sign = glob.substr(0, glob.starts_with('!') ? 1 : 0);
    std::string body(glob.substr(sign.size()));
    std::error_code ec;
    if (body.find('{') == std::string::npos && body.find(',') != std::string::npos &&
        !std::filesystem::exists(root / body, ec)) {
        if (auto list = comma_list(body)) {
            body = std::move(*list);
        }
    }
    body = meant_one(body, root, cwd, slash);
    if (body.find('{') == std::string::npos) {
        return std::format("{}{}", sign, body);
    }
    // Of `{./src/*.c,docs}` each alternative is a glob of its own.
    const auto each = search::expand_braces(body);
    if (!each || each->size() < 2) {
        return std::format("{}{}", sign, body); // too many, which the tool says, or a name with one
    }
    std::string list;
    bool other = false;
    for (const auto& one : *each) {
        const auto meant = meant_one(one, root, cwd, slash);
        other = other || meant != one;
        if (meant.contains(',')) { // it would be two in a list
            return std::format("{}{}", sign, body);
        }
        list += std::format("{}{}", list.empty() ? "" : ",", meant);
    }
    return other ? std::format("{}{{{}}}", sign, list) : std::format("{}{}", sign, body);
}

} // namespace lol::tools
