#include "lol/agent/context.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/index_git.hpp"
#include "lol/tools/process.hpp"

#include <sys/utsname.h>

#include <boost/asio/experimental/awaitable_operators.hpp>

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
#include <set>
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

} // namespace

std::string Remote::login() const {
    // Enterprise hosts: github.<company>, <company>.ghe.com. By another name lol cannot know.
    if (!host.contains("github") && !host.ends_with(".ghe.com")) {
        return {};
    }
    const bool usual = host == "github.com" || !host.contains('.');
    return usual ? "gh auth login" : "gh auth login --hostname " + host;
}

namespace {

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
    if (const auto login = remote.login(); !login.empty()) {
        return std::format("{}, but no PRs from here: gh is missing or not logged in (`{}` is the "
                           "user's to run)",
                           where,
                           login);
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

// ---- the cached part of a system prompt, in pieces ----
// prompts/system.md, system_prompt() and InstructionSet::render() write what is read here.

constexpr std::string_view kProject = "\n# Project instructions\n";
constexpr std::string_view kNoFiles = "(none found)";
constexpr std::string_view kFile = "<instructions path=\"";
constexpr std::string_view kFileText = "\">\n";
constexpr std::string_view kFileEnd = "\n</instructions>\n";
constexpr std::string_view kToRead = "Not inlined (read when relevant):";
constexpr std::string_view kNotLoaded = "Agent files lol could not load:";
constexpr std::string_view kSkills = "# Skills";
constexpr std::string_view kRoles = "# Roles";

struct PromptParts {
    struct File {
        std::string_view path;
        std::string_view text;
    };

    // `- name: what it is` rows under a heading and what lol says of them.
    struct List {
        std::string_view name;
        std::string_view heading; // from its name to the first row
        std::vector<std::string_view> rows;
    };

    explicit PromptParts(std::string_view prompt);

    std::string_view own; // up to where the project's begins; all of it: nothing of a project
    std::vector<File> files;
    std::string_view rest; // the lists, as they stand
    std::vector<List> lists;
};

// Is this what stands behind a file? Its text may hold the closing line too, quoted.
bool follows_file(std::string_view rest) {
    const auto below = [&](std::string_view blank, std::string_view name) {
        return rest.starts_with(blank) && rest.substr(blank.size()).starts_with(name);
    };
    return below("", kFile) || below("", kToRead) || below("\n", kNotLoaded) ||
           below("\n\n", kSkills);
}

PromptParts::PromptParts(std::string_view prompt) : own(prompt) {
    const auto at = prompt.find(kProject);
    const auto begin = at == std::string_view::npos ? at : prompt.find('\n', at + kProject.size());
    if (begin == std::string_view::npos) {
        return;
    }
    own = prompt.substr(0, begin);
    rest = prompt.substr(begin + 1);
    if (rest.starts_with(kNoFiles)) {
        rest.remove_prefix(kNoFiles.size());
    }
    while (rest.starts_with(kFile)) {
        const auto text = rest.find(kFileText);
        auto end = rest.find(kFileEnd, text);
        while (end != std::string_view::npos && !follows_file(rest.substr(end + kFileEnd.size()))) {
            end = rest.find(kFileEnd, end + 1);
        }
        if (end == std::string_view::npos) {
            break;
        }
        const auto from = text + kFileText.size();
        files.push_back({.path = rest.substr(kFile.size(), text - kFile.size()),
                         .text = rest.substr(from, end - from)});
        rest.remove_prefix(end + kFileEnd.size());
    }
    constexpr std::array kNames{kToRead, kNotLoaded, kSkills, kRoles};
    std::size_t piece = 0; // where the heading or the row begins that a line may go on with
    for (std::size_t from = 0; from < rest.size();) {
        const auto end = std::min(rest.find('\n', from), rest.size());
        const auto line = rest.substr(from, end - from);
        if (std::ranges::contains(kNames, line)) {
            piece = from;
            lists.push_back({.name = line, .heading = line, .rows = {}});
        } else if (!lists.empty() && line.starts_with("- ")) {
            piece = from;
            lists.back().rows.push_back(line);
        } else if (!lists.empty() && !line.empty()) {
            auto& list = lists.back();
            (list.rows.empty() ? list.heading : list.rows.back()) = rest.substr(piece, end - piece);
        }
        from = end + 1;
    }
}

// `- name: …` → name. The roles that did not fit are counted (`- +3 more`): no name.
std::string_view row_name(std::string_view row) {
    row.remove_prefix(2);
    return row.starts_with('+') ? std::string_view{} : row.substr(0, row.find(": "));
}

using Paragraphs = std::vector<std::string_view>;

// Each file's paragraphs, as discovery takes them: one that several files have stands in the first.
// What a reminder told is the whole file, so only so can it be held against a prompt.
std::vector<Paragraphs> as_discovered(const std::vector<PromptParts::File>& files) {
    std::set<std::string_view> seen;
    std::vector<Paragraphs> out;
    for (const auto& file : files) {
        auto& mine = out.emplace_back();
        for (const auto part : std::views::split(file.text, std::string_view{"\n\n"})) {
            const auto one = trim(std::string_view{part});
            if (!one.empty() && seen.insert(one).second) {
                mine.push_back(one);
            }
        }
    }
    return out;
}

std::string files_news(const PromptParts& then, const PromptParts& now) {
    const auto old = as_discovered(then.files);
    const auto fresh = as_discovered(now.files);
    const auto of = [](const PromptParts& parts, const std::vector<Paragraphs>& texts, auto path) {
        const auto it = std::ranges::find(parts.files, path, &PromptParts::File::path);
        return it == parts.files.end()
                   ? Paragraphs{}
                   : texts.at(static_cast<std::size_t>(it - parts.files.begin()));
    };
    std::string out;
    // The whole text of a file that differs, in whatever: a rule means what it stands under.
    for (const auto& file : now.files) {
        if (of(then, old, file.path) == of(now, fresh, file.path)) {
            continue;
        }
        out += file.text.size() > imports::kInstructionBudget
                   ? std::format("{} changed ({} KB): read it, its rules apply now\n",
                                 file.path,
                                 file.text.size() / 1024)
                   : std::format("{} changed. It says now (this replaces what you have of it):\n"
                                 "{}{}{}{}{}",
                                 file.path,
                                 kFile,
                                 file.path,
                                 kFileText,
                                 file.text,
                                 kFileEnd);
    }
    const auto listed = std::ranges::find(now.lists, kToRead, &PromptParts::List::name);
    for (const auto& file : then.files) {
        if (std::ranges::contains(now.files, file.path, &PromptParts::File::path) ||
            of(then, old, file.path).empty()) {
            continue;
        }
        // Its row says why: mostly that the files are too much together, and it is to be read.
        const bool to_read =
            listed != now.lists.end() && std::ranges::contains(listed->rows, file.path, &row_name);
        out += to_read ? std::format("{} is not shown any more, see the list below: what you have "
                                     "of it may be old\n",
                                     file.path)
                       : std::format("{} says nothing of its own any more: what you have of it "
                                     "applies only where another file here says it\n",
                                     file.path);
    }
    return out;
}

std::string list_news(const PromptParts::List& then, const PromptParts::List& now) {
    std::string rows;
    for (const auto row : now.rows) {
        if (!std::ranges::contains(then.rows, row)) {
            rows += std::format("{}\n", row);
        }
    }
    std::string gone;
    for (const auto row : then.rows) {
        if (const auto name = row_name(row);
            !name.empty() && !std::ranges::contains(now.rows, name, &row_name)) {
            gone += std::format("{}{}", gone.empty() ? "" : ", ", name);
        }
    }
    if (!gone.empty()) {
        rows += std::format("- no longer in this list: {}\n", gone);
    }
    return rows.empty() ? rows
                        : std::format("{}\n{}", now.rows.empty() ? then.name : now.heading, rows);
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

namespace {

// Why there is no summary, from what a git that failed `said`.
std::string why_no_git(std::string_view said) {
    if (const auto let_in = tools::gitq::safe_directory_command(said)) {
        return std::format("refused: another user owns this repository, so no git command works "
                           "in it before: {}",
                           *let_in);
    }
    if (said.contains("not a git repository")) {
        return "not a git repository";
    }
    const auto at = said.find("fatal: ");
    return std::format("unknown (git status: {})",
                       first_line(said.substr(at == std::string_view::npos ? 0 : at)));
}

} // namespace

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
    // Git walks every file for the counts and once more for the tree, and the first request waits:
    // side by side. The paths are cut to three levels in the pipe, so 100k files send little.
    auto counted =
        shell.run(std::format("git status --porcelain=v2 --branch && echo '{}' && git remote -v",
                              kRemotesMarker),
                  cwd);
    auto listed = shell.run("git ls-files --cached --others --exclude-standard | cut -d/ -f1-3 | "
                            "sort -u",
                            cwd);
    using namespace boost::asio::experimental::awaitable_operators;
    auto looked = co_await (std::move(counted) && std::move(listed));
    auto& [status, paths] = looked;
    // Paths of a cut output end mid-name: the filesystem's tree is better than a broken one.
    const bool in_git = status && status->exit_code == 0;
    env.tree = in_git && paths && paths->exit_code == 0 && !paths->truncated
                   ? tree_of_paths(paths->output)
                   : list_tree(cwd);
    if (!in_git) {
        env.git = status ? why_no_git(status->output)
                         : std::format("unknown (git status: {})", status.error());
        co_return env;
    }
    const std::string_view said{status->output};
    const auto remotes = said.find(std::format("\n{}", kRemotesMarker));
    if (remotes != std::string_view::npos) {
        env.remote = Remote::from(said.substr(remotes + 1 + kRemotesMarker.size()));
    }
    constexpr std::string_view kHead = "# branch.head ";
    std::string_view branch = "HEAD";
    std::size_t modified = 0;
    std::size_t untracked = 0;
    for (const auto part : std::views::split(said.substr(0, remotes), '\n')) {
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

PromptNews prompt_news(std::string_view then, std::string_view now) {
    const PromptParts old(then);
    const PromptParts fresh(now);
    PromptNews out{.text = files_news(old, fresh), .untold = old.own != fresh.own};
    const auto in = [](const PromptParts& parts, std::string_view name) {
        const auto it = std::ranges::find(parts.lists, name, &PromptParts::List::name);
        return it == parts.lists.end() ? PromptParts::List{.name = name, .heading = {}, .rows = {}}
                                       : *it;
    };
    for (const auto name : {kToRead, kNotLoaded, kSkills, kRoles}) {
        const auto before = in(old, name);
        const auto after = in(fresh, name);
        out.text += list_news(before, after);
        out.untold = out.untold || (!before.heading.empty() && !after.heading.empty() &&
                                    before.heading != after.heading);
    }
    if (!out.text.empty()) {
        out.text.pop_back();
        out.text =
            "The project instructions, or the lists in your system prompt, changed since you "
            "last saw them. What is different now:\n" +
            out.text;
    }
    return out;
}

std::string prompt_after(std::string_view prompt, const imports::InstructionEdits::Edit& edit) {
    const PromptParts parts(prompt);
    if (parts.own.size() == prompt.size()) {
        return std::string(prompt); // it shows nothing of a project
    }
    auto out = std::format("{}\n", parts.own);
    const auto add = [&out](std::string_view path, std::string_view text) {
        out += std::format("{}{}{}{}{}", kFile, path, kFileText, text, kFileEnd);
    };
    bool placed = !edit.text;
    for (const auto& file : parts.files) {
        if (file.path == edit.path) {
            if (edit.text) { // in its place: of a paragraph two files have, the first shows it
                add(edit.path, *edit.text);
            }
            placed = true;
        } else if (!file.path.starts_with(edit.path + "/")) { // of a directory, all that is in it
            add(file.path, file.text);
        }
    }
    if (!placed && edit.text) {
        add(edit.path, *edit.text);
    }
    return out.append(parts.rest);
}

} // namespace lol::agent
