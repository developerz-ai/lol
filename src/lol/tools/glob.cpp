// glob (contracts § 3): paths matching a pattern, newest first, max 500. One walk serves every
// brace alternative and enters only their literal directory prefixes (`src/api/**/*.ts` walks only
// src/api); it follows the same rules as grep: .gitignore honoured, .git and dependency dirs never
// entered, untracked build output pruned with a note.

#include "lol/tools/builtin.hpp"
#include "lol/tools/index_git.hpp"
#include "lol/tools/near.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lol::tools {

namespace {

namespace asio = boost::asio;

constexpr std::size_t kMaxResults = 500;

// The alternatives that start under the walk base share one walk from it: it enters only the
// directories on the way to, or below, their literal prefixes, and one file is matched against
// every pattern. An alternative whose prefix leaves the base (`../x/*.ts`, `/abs/*.ts`) walks from
// its own prefix, skipped when an enclosing .gitignore ignores it, as a walk from the top would.
struct Plan {
    std::vector<std::string> patterns; // from the base
    std::vector<std::string> prefixes; // their literal directory prefixes ("" = the base)
    std::map<std::filesystem::path, std::vector<std::string>> outside; // root → its patterns
};

Plan plan_of(const std::vector<std::string>& alternatives,
             const std::filesystem::path& base,
             const Ctx& ctx) {
    Plan plan;
    for (const auto& alt : alternatives) {
        const auto split = search::split_glob(alt);
        if (split.prefix.empty()) {
            plan.patterns.push_back(split.rest);
            plan.prefixes.emplace_back();
            continue;
        }
        const auto given = base / split.prefix; // the prefix alone, where that is absolute
        // Behind a link `..` is the parent of what that leads to: only the file system knows.
        const bool climbs = std::format("/{}/", split.prefix).contains("/../");
        const auto root = climbs ? ctx.resolve(given.native()) : given.lexically_normal();
        auto rel = root.lexically_relative(climbs ? ctx.resolve((base / ".").native()) : base)
                       .generic_string();
        if (rel.empty() || rel.starts_with("..")) {
            plan.outside[root].push_back(split.rest);
            continue;
        }
        if (rel == ".") {
            rel.clear();
        }
        plan.patterns.push_back(rel.empty() ? split.rest : rel + "/" + split.rest);
        plan.prefixes.push_back(std::move(rel));
    }
    return plan;
}

asio::awaitable<ToolResult> run_glob(const Args& args, Ctx& ctx) {
    if (args.at("pattern").as_string().empty()) {
        co_return fail("pattern is empty");
    }
    const auto base = args.contains("path") ? ctx.resolve(args.at("path").as_string()) : ctx.cwd;
    const auto pattern = meant_glob(args.at("pattern").as_string(), base, ctx.cwd);
    const auto shown = shown_glob(args.at("pattern").as_string(), pattern);
    if (search::in_lol_state(base)) {
        co_return fail(search::lol_state_refused(search::display_path(base, ctx.cwd)));
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(base, ec)) {
        const auto near =
            std::filesystem::exists(base, ec) ? std::nullopt : nearest_path(base, ctx.cwd);
        co_return fail(std::format(
            "{}: not a directory{}",
            search::display_path(base, ctx.cwd),
            near ? std::format("; did you mean path \"{}\"?", search::display_path(*near, ctx.cwd))
                 : std::string()));
    }
    auto alternatives = search::expand_glob(pattern);
    if (!alternatives) {
        co_return fail(alternatives.error());
    }
    const auto plan = plan_of(*alternatives, base, ctx);

    // Every walk the pattern needs, with what git tracks under its root (asked first: git runs
    // as a child process, the walks then run on the blocking pool).
    struct Job {
        search::WalkOptions options;
        const std::vector<std::string>* patterns;
        std::string shown; // the root as displayed, prefixed to its pruned dirs ("" = the base)
    };

    std::vector<Job> jobs;
    if (!plan.patterns.empty()) {
        const search::PrefixGate gate(plan.prefixes);
        // awaited apart: GCC mishandles co_await inside a braced initializer
        auto tracked = co_await gitq::tracked_prunables(base, ctx);
        if (!tracked) {
            co_return fail(tracked.error());
        }
        Job job{.options = {.root = base,
                            .skip = {ctx.scratch_dir},
                            .rules = search::rules_for(base, ctx.cwd),
                            .ignore_base = ctx.cwd,
                            .tracked = std::move(*tracked),
                            .mtime = true,
                            .name_ignored = true},
                .patterns = &plan.patterns,
                .shown = {}};
        // Always gated, even when one alternative covers everything: a prefix another
        // alternative names (`{dist/*.cpp,*.hpp}`) must still be `named`, or it is pruned.
        job.options.enter = gate;
        jobs.push_back(std::move(job));
    }
    for (const auto& [root, patterns] : plan.outside) {
        if (search::in_lol_state(root)) {
            co_return fail(search::lol_state_refused(search::display_path(root, ctx.cwd)));
        }
        if (!std::filesystem::is_directory(root, ec)) {
            continue;
        }
        auto tracked = co_await gitq::tracked_prunables(root, ctx);
        if (!tracked) {
            co_return fail(tracked.error());
        }
        jobs.push_back(Job{.options = {.root = root,
                                       .skip = {ctx.scratch_dir},
                                       .root_may_be_ignored = true,
                                       .ignore_base = base,
                                       .tracked = std::move(*tracked),
                                       .mtime = true,
                                       .name_ignored = true},
                           .patterns = &patterns,
                           .shown = search::display_path(root, ctx.cwd)});
    }
    // Walks from two roots (an outside one may lie above the base) can list a file twice, saved in
    // between with two times: then every path is kept, absolute, before the newest are taken.
    const bool many = jobs.size() > 1;
    std::unordered_map<std::string, std::int64_t> met; // to its mtime
    search::NewestFiles newest(kMaxResults);
    std::size_t unreadable = 0;
    search::FirstFew pruned;
    search::FirstFew ignored; // what would match, were it not for an ignore file
    const auto& pool = ctx.services.blocking;
    co_await offload(pool, [&](std::stop_token stop) {
        for (auto& job : jobs) {
            job.options.pool = pool;
            job.options.stop = stop;
            job.options.keep = [patterns = job.patterns](std::string_view rel) {
                return std::ranges::any_of(
                    *patterns, [rel](const std::string& p) { return search::wildmatch(p, rel); });
            };
            auto stats = search::walk(job.options, [&](const search::WalkEntry& e) {
                if (many) {
                    met.insert_or_assign(e.path().native(), e.mtime_ns);
                } else {
                    newest.add(e.rel, e.mtime_ns);
                }
                return true;
            });
            unreadable += stats.unreadable;
            for (auto& name : stats.pruned.names) {
                name = job.shown.empty() ? name : std::format("{}/{}", job.shown, name);
            }
            pruned.add(stats.pruned);
            for (auto& name : stats.ignored.names) {
                name = search::display_path(job.options.root / name, ctx.cwd);
            }
            ignored.add(stats.ignored);
        }
        return true;
    });
    for (const auto& [path, mtime_ns] : met) {
        newest.add(path, mtime_ns);
    }
    const auto total = newest.seen();
    const auto found = newest.take();
    for (auto& job : jobs) {
        if (!found.empty() || ignored.count > 0) {
            break;
        }
        auto hidden = co_await gitq::tracked_ignored(job.options.root, ctx);
        if (!hidden) {
            co_return fail(hidden.error());
        }
        for (const auto& rel : *hidden) {
            if (job.options.keep(rel)) {
                ignored.add(search::display_path(job.options.root / rel, ctx.cwd));
            }
        }
    }
    std::string out;
    std::string first_quoted;
    for (const auto& f : found) {
        const auto path = many ? std::filesystem::path(f.path) : jobs.front().options.root / f.path;
        auto name = search::quoted_name(search::display_path(path, ctx.cwd));
        if (first_quoted.empty() && name.starts_with('"')) {
            first_quoted = name;
        }
        out += name;
        out += '\n';
    }
    if (found.empty()) {
        out = std::format("no files match {}\n", shown);
        if (pattern.find('/') == std::string::npos) { // `*.ts` looks in this directory only
            out += std::format("[in subdirectories too: glob {{pattern: \"**/{}\"}}]\n", shown);
        }
        if (ignored.count > 0) { // "no files" alone reads as "there is none"
            for (auto& name : ignored.names) {
                name = search::quoted_name(name);
            }
            out += std::format("[not listed, .gitignore hides it: {}]\n", ignored.list());
        }
    } else if (total > found.size()) {
        out += std::format("{} more; narrow the pattern (a directory prefix, an extension) or "
                           "search inside one: glob {{pattern: \"{}\", path: \"<dir>\"}}\n",
                           total - found.size(),
                           shown);
    }
    if (!first_quoted.empty()) {
        out += search::quoted_note(first_quoted) + "\n";
    }
    if (unreadable > 0) {
        out += std::format("[{} directories could not be read]\n", unreadable);
    }
    if (const auto note = search::pruned_note(pruned); !note.empty()) {
        out += std::format("[{}]\n", note);
    }
    out.pop_back();
    co_return ok(std::move(out));
}

} // namespace

constexpr std::string_view kGlobSchema = R"json({
    "type": "object",
    "properties": {
        "pattern": {"type": "string", "description": "e.g. src/**/*.{ts,tsx}"},
        "path": {"type": "string", "description": "default: the cwd"}
    },
    "required": ["pattern"]
})json";

Tool glob_tool() {
    return Tool{
        .name = "glob",
        .description =
            "List files by path pattern, newest first (max 500), .gitignore honoured. `**` "
            "crosses directories.",
        .schema = schema(kGlobSchema),
        .run = run_glob,
    };
}

} // namespace lol::tools
