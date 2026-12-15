// glob (contracts § 3): paths matching a pattern, newest first, max 500. The walk starts at the
// pattern's longest literal directory prefix (`src/api/**/*.ts` walks only src/api) and follows
// the same rules as grep: .gitignore honoured, .git and dependency dirs never entered.

#include "lol/tools/builtin.hpp"
#include "lol/tools/walk.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools {

namespace {

namespace asio = boost::asio;

constexpr std::size_t kMaxResults = 500;

struct Found {
    std::filesystem::path path;
    std::filesystem::file_time_type mtime;
};

// A literal prefix below `base` that passes through a symlink: the walk never follows one, so
// `src/link/*.ts` must not list what `src/**/*.ts` skips.
bool through_symlink(const std::filesystem::path& base, const std::filesystem::path& root) {
    const auto rel = root.lexically_relative(base);
    if (rel.empty() || rel.begin()->string() == "..") {
        return false; // an absolute prefix elsewhere: the caller named it
    }
    auto at = base;
    for (const auto& part : rel) {
        if (part == ".") {
            continue;
        }
        at /= part;
        std::error_code ec;
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(at, ec))) {
            return true;
        }
    }
    return false;
}

asio::awaitable<ToolResult> run_glob(const Args& args, Ctx& ctx) {
    const std::string pattern(args.at("pattern").as_string());
    if (pattern.empty()) {
        co_return fail("pattern is empty");
    }
    const auto base = args.contains("path") ? ctx.resolve(args.at("path").as_string()) : ctx.cwd;
    std::error_code ec;
    if (!std::filesystem::is_directory(base, ec)) {
        co_return fail(std::format("{}: not a directory", base.string()));
    }
    auto alternatives = search::expand_braces(pattern);
    if (!alternatives) {
        co_return fail(alternatives.error());
    }
    std::map<std::filesystem::path, std::filesystem::file_time_type> hits;
    std::size_t unreadable = 0;
    for (const auto& alt : *alternatives) {
        const auto split = search::split_glob(alt);
        const auto root = split.prefix.empty() ? base
                                               : (std::filesystem::path(split.prefix).is_absolute()
                                                      ? std::filesystem::path(split.prefix)
                                                      : base / split.prefix)
                                                     .lexically_normal();
        if (!std::filesystem::is_directory(root, ec) || through_symlink(base, root)) {
            continue;
        }
        const auto stats = search::walk(
            search::WalkOptions{.root = root,
                                .skip = {ctx.scratch_dir},
                                .gitignore = true,
                                .root_may_be_ignored = !split.prefix.empty(),
                                .ignore_base = base},
            [&](const search::WalkEntry& e) {
                if (search::wildmatch(split.rest, e.rel)) {
                    std::error_code mec;
                    hits.emplace(e.path, std::filesystem::last_write_time(e.path, mec));
                }
                return true;
            });
        unreadable += stats.unreadable_dirs;
    }
    std::vector<Found> found;
    found.reserve(hits.size());
    for (auto& [p, t] : hits) {
        found.push_back(Found{.path = p, .mtime = t});
    }
    std::ranges::sort(found, [](const Found& a, const Found& b) {
        return a.mtime != b.mtime ? a.mtime > b.mtime : a.path < b.path;
    });
    std::string out;
    for (std::size_t i = 0; i < found.size() && i < kMaxResults; ++i) {
        out += search::display_path(found[i].path, ctx.cwd);
        out += '\n';
    }
    if (found.empty()) {
        out = std::format("no files match {}\n", pattern);
    } else if (found.size() > kMaxResults) {
        out += std::format("{} more; narrow the pattern\n", found.size() - kMaxResults);
    }
    if (unreadable > 0) {
        out += std::format("[{} directories could not be read]\n", unreadable);
    }
    out.pop_back();
    co_return ok(std::move(out));
}

} // namespace

constexpr std::string_view kGlobSchema = R"json({
    "type": "object",
    "properties": {
        "pattern": {"type": "string", "description": "glob, e.g. src/**/*.{ts,tsx}"},
        "path": {"type": "string", "description": "directory to search from (default: the cwd)"}
    },
    "required": ["pattern"]
})json";

Tool glob_tool() {
    return Tool{
        .name = "glob",
        .description =
            "List files whose path matches a glob, newest first (max 500). Use this to find files "
            "by name or extension before reading them. `*` and `?` stay within one directory, "
            "`**` crosses directories (`**/*.ts` = every .ts file), `{a,b}` alternatives, `[...]` "
            "classes. Matched against paths relative to `path` (default: the cwd). Honours "
            ".gitignore; .git and dependency dirs are skipped.",
        .schema = schema(kGlobSchema),
        .run = run_glob,
    };
}

} // namespace lol::tools
