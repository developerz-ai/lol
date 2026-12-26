#include "lol/agent/context.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/tools/process.hpp"

#include <sys/utsname.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <ctime>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <ranges>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::agent {

namespace fs = std::filesystem;

namespace {

constexpr std::array kOpaqueDirs = {
    std::string_view{".git"},
    std::string_view{"node_modules"},
    std::string_view{"tmp"},
    std::string_view{"build"},
    std::string_view{"target"},
    std::string_view{".venv"},
    std::string_view{"dist"},
    std::string_view{"__pycache__"},
};

struct Listing {
    std::vector<std::string> dirs;
    std::vector<std::string> files;
};

Listing list_dir(const fs::path& dir) {
    Listing l;
    std::error_code ec;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator();
         it.increment(ec)) {
        std::error_code tec;
        auto name = it->path().filename().string();
        if (it->is_directory(tec)) {
            l.dirs.push_back(std::move(name));
        } else {
            l.files.push_back(std::move(name));
        }
    }
    std::ranges::sort(l.dirs);
    std::ranges::sort(l.files);
    return l;
}

bool opaque(std::string_view dir) {
    return std::ranges::find(kOpaqueDirs, dir) != kOpaqueDirs.end();
}

// A two-level tree: the top level, and below each dir its own listing.
struct Tree {
    Listing top;
    std::map<std::string, Listing, std::less<>> below; // by top-level dir name
};

// Every top-level name first; then the room left goes one entry per dir per round, so each dir
// shows its first entries before any dir shows more.
std::string render(Tree& tree, std::size_t max_entries) {
    std::size_t total = tree.top.dirs.size() + tree.top.files.size();
    for (const auto& d : tree.top.dirs) {
        if (const auto it = tree.below.find(d); it != tree.below.end() && !opaque(d)) {
            total += it->second.dirs.size() + it->second.files.size();
        }
    }
    std::size_t room = max_entries;
    const auto take = [&room](std::size_t want) {
        const auto got = std::min(want, room);
        room -= got;
        return got;
    };
    const auto top_dirs = take(tree.top.dirs.size());
    const auto top_files = take(tree.top.files.size());
    // sizes[i]: what top dir i holds; shown[i]: how many of those are listed.
    std::vector<std::size_t> sizes(top_dirs, 0);
    for (std::size_t i = 0; i < top_dirs; ++i) {
        const auto& d = tree.top.dirs[i];
        if (const auto it = tree.below.find(d); it != tree.below.end() && !opaque(d)) {
            sizes[i] = it->second.dirs.size() + it->second.files.size();
        }
    }
    std::vector<std::size_t> shown(top_dirs, 0);
    for (bool more = true; more && room > 0;) {
        more = false;
        for (std::size_t i = 0; i < top_dirs && room > 0; ++i) {
            if (shown[i] < sizes[i]) {
                ++shown[i];
                --room;
                more = true;
            }
        }
    }
    std::string out;
    std::size_t listed = top_dirs + top_files;
    for (std::size_t i = 0; i < top_dirs; ++i) {
        const auto& d = tree.top.dirs[i];
        out += std::format("  {}/\n", d);
        if (shown[i] == 0) {
            continue;
        }
        const auto& sub = tree.below.find(d)->second;
        std::size_t n = 0;
        for (const auto& sd : sub.dirs) {
            if (n++ < shown[i]) {
                out += std::format("    {}/\n", sd);
            }
        }
        for (const auto& sf : sub.files) {
            if (n++ < shown[i]) {
                out += std::format("    {}\n", sf);
            }
        }
        listed += shown[i];
    }
    for (std::size_t i = 0; i < top_files; ++i) {
        out += std::format("  {}\n", tree.top.files[i]);
    }
    if (total > listed) {
        out += std::format("  … {} more entries (use glob)\n", total - listed);
    }
    return out;
}

void sort_unique(std::vector<std::string>& names) {
    std::ranges::sort(names);
    const auto [first, last] = std::ranges::unique(names);
    names.erase(first, last);
}

// The host a git URL names, never what else it holds (a login, a token); empty: a path here.
std::string host_of(std::string_view url) {
    const auto scheme = url.find("://");
    std::string_view host;
    if (scheme != std::string_view::npos) { // https://user:token@host:443/team/repo.git
        const auto rest = url.substr(scheme + 3);
        const auto slash = std::min(rest.find('/'), rest.size());
        if (url.starts_with("file:")) {
            return {};
        }
        if (rest.find('@', slash) != std::string_view::npos) {
            return "a host lol cannot tell"; // a password with a `/` in it: this may be part of it
        }
        host = rest.substr(0, slash);
        host = host.substr(host.rfind('@') + 1); // npos + 1: all of it
        const auto port = host.find(':', host.starts_with('[') ? host.find(']') : 0);
        host = host.substr(0, port);
    } else { // git@host:team/repo.git, or a path (a colon after a slash is part of a name)
        const auto colon = url.find(':');
        if (colon == std::string_view::npos || url.find('/') < colon) {
            return {};
        }
        host = url.substr(0, colon);
        host = host.substr(host.rfind('@') + 1);
    }
    std::string out(host);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// One line of facts; what "done" is for each stands in goal.md (§ Until it is done).
std::string remote_line(const Remote& remote, std::optional<bool> prs) {
    if (remote.name.empty()) {
        return "none";
    }
    if (remote.host.empty()) {
        return std::format("{}, a repository by path: no GitHub, so no PRs, and no login changes "
                           "that",
                           remote.name);
    }
    const auto where = std::format("{} on {}", remote.name, remote.host);
    if (!prs) {
        return where;
    }
    if (*prs) {
        return where + ": PRs work";
    }
    // Enterprise hosts: github.<company>, <company>.ghe.com. By another name lol cannot know.
    if (remote.host.contains("github") || remote.host.ends_with(".ghe.com")) {
        return std::format("{}, but no PRs from here: gh is missing or not logged in (`gh auth "
                           "login{}` is the user's to run)",
                           where,
                           remote.host == "github.com" || !remote.host.contains('.')
                               ? ""
                               : " --hostname " + remote.host);
    }
    return where + ": no GitHub that gh knows, so no PRs from here";
}

// Named, so that the agent knows before it tries something out: git shows no change in an ignored
// file, and brings none back.
std::string data_line(const std::vector<std::string>& files) {
    constexpr std::size_t kNamed = 5;
    std::string out;
    for (const auto& file : files | std::views::take(kNamed)) {
        out += out.empty() ? "" : ", ";
        for (const char c : file) {
            out += c == '\n' ? std::string("\\n") : std::string(1, c);
        }
    }
    if (files.size() > kNamed) {
        out += std::format(" and {} more", files.size() - kNamed);
    }
    return std::format("- data files (the user's: try things on a copy): {}\n", out);
}

// Today where the user is: "tomorrow" in a goal means their tomorrow. localtime_r reads TZ and
// /etc/localtime, and needs no tz database in a static build.
std::string local_date() {
    const auto now = std::time(nullptr);
    std::tm tm{};
    std::array<char, 16> out{};
    if (::localtime_r(&now, &tm) == nullptr ||
        std::strftime(out.data(), out.size(), "%Y-%m-%d", &tm) == 0) {
        return std::format("{:%Y-%m-%d}",
                           std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now()));
    }
    return out.data();
}

// What python goes by, where it has only one of its two names: a turn went to the other one.
std::string python_name() {
    const bool python3 = !tools::find_program("python3").empty();
    const bool python = !tools::find_program("python").empty();
    if (python3 == python) {
        return {};
    }
    return python3 ? " (python3, no python)" : " (python, no python3)";
}

std::string os_name() {
    utsname u{};
    if (::uname(&u) != 0) {
        return "linux";
    }
    return std::format("{} {} {}",
                       std::string_view(u.sysname),
                       std::string_view(u.release),
                       std::string_view(u.machine));
}

} // namespace

Remote Remote::from(std::string_view listing) {
    Remote out;
    for (const auto part : std::views::split(listing, '\n')) { // "<name>\t<url> (fetch)"
        const std::string_view line{part};
        const auto tab = line.find('\t');
        if (tab == std::string_view::npos || tab == 0) {
            continue;
        }
        const auto name = line.substr(0, tab);
        const auto url = line.substr(tab + 1);
        if (out.name.empty() || (name == "origin" && out.name != "origin")) {
            out =
                Remote{.name = std::string(name), .host = host_of(url.substr(0, url.rfind(" (")))};
        }
    }
    return out;
}

std::string Environment::render() const {
    // The rule beside the path: subagents read this block too.
    const auto pad = scratchpad.empty()
                         ? std::string{}
                         : std::format("- scratchpad: {0} (one-off scripts and temp files, run by "
                                       "path: `python3 {0}/x.py`; deleted when lol exits: what to "
                                       "keep goes in the repo or the scratch dir)\n",
                                       scratchpad);
    return std::format("- cwd: {}\n{}- OS: {}\n- date: {}\n- model: {}\n- staff: {}\n{}- git: {}\n"
                       "{}{}- tree (2 levels):\n{}",
                       cwd,
                       pad,
                       os,
                       date,
                       model,
                       staff,
                       user.empty() ? std::string{} : std::format("- user: {}\n", user),
                       git,
                       remote ? std::format("- remote: {}\n", remote_line(*remote, prs))
                              : std::string{},
                       data_files.empty() ? std::string{} : data_line(data_files),
                       tree);
}

std::string list_tree(const fs::path& dir, std::size_t max_entries) {
    Tree tree{.top = list_dir(dir), .below = {}};
    for (const auto& d : tree.top.dirs) {
        if (!opaque(d)) {
            tree.below.emplace(d, list_dir(dir / d));
        }
    }
    return render(tree, max_entries);
}

std::string tree_of_paths(std::string_view paths, std::size_t max_entries) {
    // `sort -u` output: a name repeats on consecutive lines, so each is stored once, and a dir's
    // listing is looked up once per run of its lines, not once per line.
    const auto add = [](std::vector<std::string>& names, std::string_view name) {
        if (names.empty() || names.back() != name) {
            names.emplace_back(name);
        }
    };
    Tree tree;
    Listing* sub = nullptr;
    std::string_view sub_name;
    for (const auto part : std::views::split(paths, '\n')) {
        std::string_view path{part};
        if (!path.empty() && path.back() == '\r') {
            path.remove_suffix(1);
        }
        const auto slash = path.find('/');
        if (path.empty()) {
            continue;
        }
        if (slash == std::string_view::npos) {
            add(tree.top.files, path);
            continue;
        }
        const auto top = path.substr(0, slash);
        add(tree.top.dirs, top);
        if (sub == nullptr || sub_name != top) {
            auto it = tree.below.find(top);
            if (it == tree.below.end()) {
                it = tree.below.emplace(std::string{top}, Listing{}).first;
            }
            sub = &it->second; // map nodes never move
            sub_name = top;
        }
        const auto rest = path.substr(slash + 1);
        if (const auto next = rest.find('/'); next != std::string_view::npos) {
            add(sub->dirs, rest.substr(0, next));
        } else if (!rest.empty()) {
            add(sub->files, rest);
        }
    }
    // Unsorted input (another git, a locale) still lists each name once.
    sort_unique(tree.top.dirs);
    sort_unique(tree.top.files);
    for (auto& [name, listing] : tree.below) {
        sort_unique(listing.dirs);
        sort_unique(listing.files);
    }
    return render(tree, max_entries);
}

boost::asio::awaitable<Environment>
probe_environment(Shell& shell, fs::path cwd, std::string model, std::string staff) {
    Environment env;
    env.cwd = cwd.string();
    env.os = os_name() + python_name();
    env.date = local_date();
    env.model = std::move(model);
    env.staff = std::move(staff);
    // One shell for the branch, the counts, the remotes and the tree: the first request waits. The
    // paths are cut to three levels in the pipe, so a repo of 100k files sends little.
    auto status = co_await shell.run(
        std::format(
            "git status --porcelain=v2 --branch && echo '{}' && git remote -v && echo '{}' "
            "&& git ls-files --cached --others --exclude-standard | cut -d/ -f1-3 | sort -u",
            kRemotesMarker,
            kTreeMarker),
        cwd);
    if (!status) {
        env.tree = list_tree(cwd);
        env.git = std::format("unknown (git status: {})", status.error());
        co_return env;
    }
    if (status->exit_code != 0) {
        env.tree = list_tree(cwd);
        env.git = "not a git repository";
        co_return env;
    }
    const std::string_view all{status->output};
    const auto marker = all.find(std::format("\n{}\n", kTreeMarker));
    // Paths of a cut output end mid-name: the filesystem's tree is better than a broken one.
    env.tree = marker == std::string_view::npos || status->truncated
                   ? list_tree(cwd)
                   : tree_of_paths(all.substr(marker + kTreeMarker.size() + 2));
    const auto counted = all.substr(0, marker);
    const auto remotes = counted.find(std::format("\n{}", kRemotesMarker));
    if (remotes != std::string_view::npos && marker != std::string_view::npos) {
        env.remote = Remote::from(counted.substr(remotes + 1 + kRemotesMarker.size()));
    }
    constexpr std::string_view kHead = "# branch.head ";
    std::string_view branch = "HEAD";
    std::size_t modified = 0;
    std::size_t untracked = 0;
    for (const auto part : std::views::split(counted.substr(0, remotes), '\n')) {
        const std::string_view line{part};
        if (line.starts_with(kHead)) {
            const auto name = line.substr(kHead.size());
            branch = name == "(detached)" ? "HEAD" : name;
        } else if (line.starts_with("? ")) {
            ++untracked;
        } else if (line.starts_with("1 ") || line.starts_with("2 ") || line.starts_with("u ")) {
            ++modified;
        }
    }
    env.git = std::format("branch {}, {} changed, {} untracked", branch, modified, untracked);
    co_return env;
}

ProjectContext ProjectContext::discover(const imports::Roots& roots,
                                        const prompt::Library& library) {
    return ProjectContext{roots,
                          imports::InstructionSet::discover(roots),
                          imports::discover_commands(roots),
                          imports::discover_roles(roots),
                          imports::discover_skills(roots, library),
                          imports::discover_mcp(roots)};
}

std::vector<tools::Watched> ProjectContext::watched() const {
    auto out = watched_before(roots);
    std::ranges::move(found(), std::back_inserter(out));
    return out;
}

std::vector<tools::Watched> ProjectContext::watched_before(const imports::Roots& roots) {
    auto out = imports::instruction_paths(roots, {});
    for (auto rows : {&imports::command_paths, &imports::role_paths, &imports::skill_paths}) {
        std::ranges::move(rows(roots), std::back_inserter(out));
    }
    return out;
}

std::vector<tools::Watched> ProjectContext::found() const {
    auto out = imports::found_instructions(roots, instructions);
    for (const auto& source : mcp.sources) {
        out.push_back({.path = source, .depth = 0});
    }
    return out;
}

LiveProject::LiveProject(imports::Roots roots,
                         const prompt::Library& library,
                         std::function<void()> after_read)
    : roots_(std::move(roots))
    , library_(library)
    , after_read_(std::move(after_read))
    , context_watch_(ProjectContext::watched_before(roots_))
    , commands_watch_(imports::command_paths(roots_)) {
    auto found = ProjectContext::discover(roots_, library_);
    if (after_read_) {
        after_read_();
    }
    const auto known = context_watch_.paths();
    if (!std::ranges::all_of(found.found(),
                             [&](const auto& w) { return std::ranges::contains(known, w); })) {
        context_watch_.set(found.watched()); // found after the stamps: what is new is read again
    }
    project_ = std::make_shared<const ProjectContext>(std::move(found));
}

std::shared_ptr<const ProjectContext> LiveProject::now() {
    const std::scoped_lock lock(mutex_);
    if (!commands_watch_.changed().empty()) { // stamped, then read
        auto next = std::make_shared<ProjectContext>(*project_);
        next->commands = imports::discover_commands(roots_);
        project_ = std::move(next);
    }
    return project_;
}

std::shared_ptr<const ProjectContext> LiveProject::reload() {
    if (context_watch_.changed().empty()) { // the new stamps, taken before the read below
        return nullptr;
    }
    auto found = ProjectContext::discover(roots_, library_);
    if (after_read_) {
        after_read_();
    }
    // What this discovery reads, exactly: an old glob's dir is dropped, a glob that reads deeper
    // is watched as deep.
    context_watch_.set(found.watched());
    const std::scoped_lock lock(mutex_);
    found.commands = project_->commands; // the catalog now() keeps, never an older read
    project_ = std::make_shared<const ProjectContext>(std::move(found));
    return project_;
}

std::string model_family(std::string_view model_id) {
    auto slash = model_id.rfind('/');
    auto name = slash == std::string_view::npos ? model_id : model_id.substr(slash + 1);
    auto end = name.find_first_of("-_.:0123456789 ");
    std::string family(name.substr(0, end));
    std::ranges::transform(
        family, family.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return family;
}

std::expected<std::string, prompt::RenderError> system_prompt(const prompt::Library& library,
                                                              const Environment& env,
                                                              const ProjectContext& project,
                                                              std::string_view scratch_dir) {
    auto tmpl = library.get("prompts/system.md");
    if (!tmpl) {
        return std::unexpected(prompt::RenderError{"prompts/system.md is not embedded"});
    }
    auto environment = env.render();
    auto instructions = project.instructions.render();
    if (instructions.empty()) {
        instructions = "(none found)";
    }
    std::string problems;
    auto note = [&](std::span<const imports::Listed> list) {
        for (const auto& p : list) {
            problems += std::format("- {}: {}\n", p.path, p.why);
        }
    };
    note(project.commands.problems);
    note(project.roles.problems);
    note(project.skills.problems);
    note(project.mcp.problems);
    if (!problems.empty()) {
        instructions += "\nAgent files lol could not load:\n" + problems;
    }
    auto skills = imports::render_skill_index(project.skills.skills);
    // With its heading, so that a repo without roles pays for no word of it.
    if (const auto roles = imports::render_role_index(project.roles.roles); !roles.empty()) {
        skills += "\n# Roles\nAgents this repo or the user made, for `task {role}`. A slice in the "
                  "area of one goes to it, before a plain worker, because its file holds the rules "
                  "of that area.\n" +
                  roles;
    }
    std::array vars{prompt::Var{"environment", environment},
                    prompt::Var{"project_instructions", instructions},
                    prompt::Var{"skills_index", skills},
                    prompt::Var{"scratch_dir", scratch_dir}};
    auto out = prompt::render(*tmpl, vars);
    if (!out) {
        return out;
    }
    auto addon = library.get(std::format("prompts/models/{}.md", model_family(env.model)));
    if (addon) {
        *out += "\n\n";
        *out += *addon;
    }
    // A Latin-1 byte in CLAUDE.md, a skill or a branch name makes every request invalid JSON.
    return simd::valid_utf8(std::move(*out));
}

SystemPrompt split_volatile(std::string full) {
    constexpr std::string_view kEnvironment = "\n# Environment\n";
    const auto at = std::string_view(full).rfind(kEnvironment);
    if (at == std::string_view::npos) {
        return SystemPrompt{.stable = std::move(full), .tail = {}};
    }
    SystemPrompt out{.stable = full.substr(0, at), .tail = full.substr(at + 1)};
    return out;
}

} // namespace lol::agent
