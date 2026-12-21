#include "lol/app/worktree.hpp"

#include "lol/app/log.hpp"
#include "lol/config/config.hpp"
#include "lol/config/env.hpp"
#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <ranges>
#include <sstream>
#include <system_error>
#include <unordered_set>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMaxName = 64;

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string tail(std::string_view text, std::size_t max = 2000) {
    return std::string{text.size() > max ? text.substr(text.size() - max) : text};
}

// `git -C <dir> args...`; the result only when git ran (exit code still to be judged).
std::expected<CommandResult, Error>
git(const RunCommand& run, const fs::path& dir, std::initializer_list<std::string_view> args) {
    std::vector<std::string> argv{"git", "-C", dir.string()};
    argv.insert(argv.end(), args.begin(), args.end());
    auto r = run(argv, dir);
    if (!r) {
        return std::unexpected(Error{.exit = Exit::stopped,
                                     .message = std::format("cannot run git: {}", r.error()),
                                     .fix = "install git and put it on PATH"});
    }
    return std::move(*r);
}

// Like git(), but a non-zero exit is an error naming the command and its stderr.
std::expected<std::string, Error>
git_ok(const RunCommand& run, const fs::path& dir, std::initializer_list<std::string_view> args) {
    auto r = git(run, dir, args);
    if (!r) {
        return std::unexpected(r.error());
    }
    if (r->exit != 0) {
        std::string cmd = "git";
        for (const auto a : args) {
            cmd += ' ';
            cmd += a;
        }
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("{} failed: {}", cmd, trim(tail(r->err))),
                  .fix = {}});
    }
    return std::move(r->out);
}

std::expected<std::string, Error> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(Error{.exit = Exit::stopped,
                                     .message = std::format("cannot read {}", path.string()),
                                     .fix = {}});
    }
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// `text` as one word of a shell command.
std::string shell_word(const std::string& text) {
    const bool plain = std::ranges::all_of(text, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view{"/._-"}.contains(c);
    });
    if (plain && !text.empty()) {
        return text;
    }
    std::string quoted = "'";
    for (const char c : text) {
        quoted += c == '\'' ? std::string{R"('\'')"} : std::string(1, c);
    }
    return quoted + "'";
}

// `git rev-parse --path-format=absolute <what>` in `dir`; nullopt when `dir` is not in a repo.
std::expected<std::optional<fs::path>, Error>
rev_parse_path(const RunCommand& run, const fs::path& dir, std::string_view what) {
    auto r = git(run, dir, {"rev-parse", "--path-format=absolute", what});
    if (!r) {
        return std::unexpected(r.error());
    }
    if (r->exit != 0) {
        return std::nullopt;
    }
    return fs::path{std::string{trim(r->out)}};
}

std::expected<std::string, Error> read_if_exists(const fs::path& path) {
    if (!fs::exists(path)) {
        return std::string{};
    }
    return read_file(path);
}

// Appends `lines` to an exclude file whose current text is `existing`, keeping what is there.
std::expected<void, Error> append_lines(const fs::path& file,
                                        std::string_view existing,
                                        const std::vector<std::string_view>& lines) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::app);
    if (!ec && !existing.empty() && existing.back() != '\n') {
        out << '\n';
    }
    for (const auto line : lines) {
        out << line << '\n';
    }
    if (ec || !out) {
        return std::unexpected(Error{.exit = Exit::stopped,
                                     .message = std::format("cannot write {}", file.string()),
                                     .fix = {}});
    }
    return {};
}

// `git check-ignore` for one path relative to `dir`.
std::expected<bool, Error>
is_ignored(const RunCommand& run, const fs::path& dir, const std::string& name) {
    auto r = git(run, dir, {"check-ignore", "-q", "--", name});
    if (!r) {
        return std::unexpected(r.error());
    }
    return r->exit == 0;
}

} // namespace

std::expected<bool, Error> exclude_lol_state(const fs::path& root, const RunCommand& run) {
    // A main checkout's .git is its common dir: git has to say only for a linked worktree or a
    // submodule, where .git is a file, and when the environment points git elsewhere. This runs on
    // every start, before the first request.
    // NOLINTBEGIN(concurrency-mt-unsafe): lol never calls setenv
    const bool overridden =
        std::getenv("GIT_DIR") != nullptr || std::getenv("GIT_COMMON_DIR") != nullptr;
    // NOLINTEND(concurrency-mt-unsafe)
    std::optional<fs::path> git_dir;
    std::error_code ec;
    if (!overridden && fs::is_regular_file(root / ".git" / "HEAD", ec)) {
        git_dir = root / ".git";
    } else {
        auto common = rev_parse_path(run, root, "--git-common-dir");
        if (!common) {
            return std::unexpected(common.error());
        }
        git_dir = std::move(*common);
    }
    if (!git_dir) {
        return false; // not a git repository: nothing to hide, nothing written
    }
    const fs::path exclude = *git_dir / "info" / "exclude";
    auto text = read_if_exists(exclude);
    if (!text) {
        return std::unexpected(text.error());
    }
    const std::string existing = std::move(*text);
    // Does a line of the exclude file already hide the dir `entry` (`a/`, or `/a`, or `a`)?
    const auto covered = [&existing](std::string_view entry) {
        const auto bare = entry.substr(0, entry.size() - 1); // without the trailing slash
        std::istringstream lines(existing);
        for (std::string line; std::getline(lines, line);) {
            auto t = trim(line);
            if (t.starts_with('/')) {
                t.remove_prefix(1);
            }
            if (t == entry || t == bare) {
                return true;
            }
        }
        return false;
    };
    std::vector<std::string_view> missing;
    for (const std::string_view entry : kLolState) {
        if (!covered(entry)) {
            missing.push_back(entry);
        }
    }
    // lol's own state dir, when the repo holds it ($HOME as a dotfiles repo): its db, locks and
    // logs must never be staged.
    std::string state_line;
    if (auto home = config::lol_home(config::process_env()); home) {
        const auto rel =
            home->lexically_normal().lexically_relative(root.lexically_normal()).generic_string();
        if (!rel.empty() && rel != "." && !rel.starts_with("..")) {
            // Literal, not a pattern: `profile[1]` would otherwise hide `profile1` instead.
            for (const char c : rel) {
                if (c == '\\' || c == '*' || c == '?' || c == '[') {
                    state_line.push_back('\\');
                }
                state_line.push_back(c);
            }
            if (!state_line.ends_with('/')) {
                state_line.push_back('/');
            }
            if (!covered(state_line)) {
                state_line.insert(0, "/");
                missing.push_back(state_line);
            }
        }
    }
    if (missing.empty()) {
        return false;
    }
    if (auto ok = append_lines(exclude, existing, missing); !ok) {
        return std::unexpected(ok.error());
    }
    return true;
}

namespace {

// Makes `name` ignored in the worktree `tree` before a secret is copied there: a `.env`
// ignored only by the main checkout's uncommitted .gitignore would otherwise show up untracked
// and be staged by the next `git add -A`. Adds `/<name>` to the shared info/exclude when
// needed. False when the worktree still does not ignore it (its own .gitignore un-ignores the
// file on purpose): the caller then does not copy.
std::expected<bool, Error>
ignore_in_tree(const fs::path& tree, const std::string& name, const RunCommand& run) {
    auto ignored = is_ignored(run, tree, name);
    if (!ignored || *ignored) {
        return ignored;
    }
    auto common = rev_parse_path(run, tree, "--git-common-dir");
    if (!common) {
        return std::unexpected(common.error());
    }
    const std::optional<fs::path> git_dir = std::move(*common);
    if (!git_dir) {
        return false;
    }
    const fs::path exclude = *git_dir / "info" / "exclude";
    auto existing = read_if_exists(exclude);
    if (!existing) {
        return std::unexpected(existing.error());
    }
    const std::string line = "/" + name;
    std::istringstream lines(*existing);
    bool present = false;
    for (std::string l; std::getline(lines, l);) {
        present = present || trim(l) == line;
    }
    if (present) {
        return false; // already excluded and still not ignored: the worktree un-ignores it
    }
    if (auto ok = append_lines(exclude, *existing, {line}); !ok) {
        return std::unexpected(ok.error());
    }
    return is_ignored(run, tree, name);
}

// Copies the main checkout's gitignored top-level `.env*` files the worktree lacks, each only
// once the worktree ignores it too.
std::expected<std::vector<fs::path>, Error>
copy_env_files(const fs::path& root, const fs::path& tree, const RunCommand& run) {
    std::vector<fs::path> copied;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        const auto name = entry.path().filename().string();
        if (!name.starts_with(".env") || !entry.is_regular_file() || fs::exists(tree / name)) {
            continue;
        }
        auto ignored = is_ignored(run, root, name);
        if (!ignored) {
            return std::unexpected(ignored.error());
        }
        if (!*ignored) {
            continue; // tracked or not ignored: git already put it there, or it is not a secret
        }
        auto hidden = ignore_in_tree(tree, name, run);
        if (!hidden) {
            return std::unexpected(hidden.error());
        }
        if (!*hidden) {
            continue; // the worktree un-ignores it: a copy there would be staged
        }
        fs::copy_file(entry.path(), tree / name, fs::copy_options::skip_existing, ec);
        if (ec) {
            return std::unexpected(Error{
                .exit = Exit::stopped,
                .message =
                    std::format("cannot copy {} into {}: {}", name, tree.string(), ec.message()),
                .fix = {}});
        }
        copied.push_back(tree / name);
    }
    if (ec) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("cannot list {}: {}", root.string(), ec.message()),
                  .fix = {}});
    }
    return copied;
}

bool is_setup_line(std::string_view command, std::string_view comment) {
    const auto cmd = lower(command);
    const auto first = cmd.substr(0, cmd.find(' '));
    const auto base = fs::path{first}.filename().string();
    if (base == "setup" || base == "setup.sh" || base == "bootstrap" || base == "bootstrap.sh") {
        return true;
    }
    for (const auto* prefix : {"make setup",
                               "just setup",
                               "npm run setup",
                               "pnpm setup",
                               "bun run setup",
                               "yarn setup",
                               "mise run setup"}) {
        if (cmd == prefix || cmd.starts_with(std::string{prefix} + " ")) {
            return true;
        }
    }
    // The comment says so when it begins with it (`# install deps`, `# setup: toolchain`); a
    // word further in (`# wipes the db; run setup first`) is no claim about this line.
    const auto note = lower(trim(comment));
    return std::ranges::any_of(std::array<std::string_view, 3>{"setup", "install", "bootstrap"},
                               [&](std::string_view word) { return note.starts_with(word); });
}

} // namespace

std::expected<void, Error> check_worktree_name(std::string_view name) {
    const bool ok =
        !name.empty() && name.size() <= kMaxName && name.front() != '.' && name.front() != '-' &&
        std::ranges::all_of(name,
                            [](char c) {
                                return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                                       c == '.' || c == '_' || c == '-';
                            }) &&
        !name.contains("..") && !name.ends_with(".lock");
    if (!ok) {
        return std::unexpected(Error{
            .exit = Exit::config,
            .message =
                std::format("bad worktree name \"{}\": use letters, digits, '.', '_', '-'", name),
            .fix = "lol -w my-branch"});
    }
    return {};
}

std::optional<SetupCommand> setup_command(std::string_view claude_md) {
    bool bash = false;
    bool in_commands = false;
    bool in_fence = false;
    std::istringstream lines{std::string{claude_md}};
    for (std::string raw; std::getline(lines, raw);) {
        const auto line = trim(raw);
        if (line.starts_with("```")) {
            in_fence = !in_fence;
            bash = lower(trim(line.substr(3))).starts_with("bash");
            continue;
        }
        if (!in_fence && line.starts_with('#')) {
            in_commands = lower(line).contains("command");
            continue;
        }
        if (!in_commands || !in_fence || line.empty() || line.starts_with('#')) {
            continue;
        }
        const auto hash = line.find(" #");
        const auto command = trim(line.substr(0, hash));
        const auto comment =
            hash == std::string_view::npos ? std::string_view{} : line.substr(hash + 2);
        if (!command.empty() && is_setup_line(command, comment)) {
            // As written: the shell reads its quotes and its comment itself.
            return SetupCommand{.line = std::string{line}, .shell = bash ? "bash" : "sh"};
        }
    }
    return std::nullopt;
}

namespace {

// In the worktree's own git dir (.git/worktrees/<name>/): git never shows it in a status.
constexpr std::string_view kSetupDone = "lol-setup-done";

// Waits for, then holds, the flock of `dir` until destroyed: two `lol -w` starts for one name take
// turns. The directory itself is locked, so no lock file is left behind. A filesystem that cannot
// lock a directory (NFS) is no reason to refuse the start: it goes on unserialised, and logs it.
tools::UniqueFd lock_dir(const fs::path& dir) {
    tools::UniqueFd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    int locked = fd.get() < 0 ? -1 : ::flock(fd.get(), LOCK_EX);
    while (locked != 0 && errno == EINTR) {
        locked = ::flock(fd.get(), LOCK_EX);
    }
    if (locked != 0) {
        log::warn(
            "worktrees: cannot lock {}: {}", dir.string(), std::generic_category().message(errno));
    }
    return fd;
}

// An existing `.claude/worktrees/<name>` is reused only when it is a worktree of this repo
// (same common git dir), checked out at its top level, on lol/<name>.
std::expected<void, Error>
check_reusable(const fs::path& repo_root, const Worktree& wt, const RunCommand& run) {
    const auto name = wt.path.filename().string();
    const auto not_ours = [&](std::string why) {
        return std::unexpected(Error{.exit = Exit::config,
                                     .message = std::format("{} {}", wt.path.string(), why),
                                     .fix = std::format("remove it, then: lol -w {}", name)});
    };
    auto top = rev_parse_path(run, wt.path, "--show-toplevel");
    if (!top) {
        return std::unexpected(top.error());
    }
    const std::optional<fs::path> top_dir = std::move(*top);
    std::error_code ec;
    if (!top_dir || !fs::equivalent(*top_dir, wt.path, ec)) {
        return not_ours("exists but is not a git worktree");
    }
    auto mine = rev_parse_path(run, repo_root, "--git-common-dir");
    auto theirs = rev_parse_path(run, wt.path, "--git-common-dir");
    if (!mine || !theirs) {
        return std::unexpected(!mine ? mine.error() : theirs.error());
    }
    const std::optional<fs::path> my_git = std::move(*mine);
    const std::optional<fs::path> their_git = std::move(*theirs);
    if (!my_git || !their_git || !fs::equivalent(*my_git, *their_git, ec)) {
        return not_ours("is a checkout of another repository, not a worktree of this one");
    }
    auto branch = git_ok(run, wt.path, {"branch", "--show-current"});
    if (!branch) {
        return std::unexpected(branch.error());
    }
    const auto current = trim(*branch);
    if (current != wt.branch) {
        return std::unexpected(Error{
            .exit = Exit::config,
            .message = std::format("{} is on {}, not {}",
                                   wt.path.string(),
                                   current.empty() ? std::string_view{"a detached HEAD"} : current,
                                   wt.branch),
            .fix = std::format("git -C {} switch {}", shell_word(wt.path.string()), wt.branch)});
    }
    return {};
}

} // namespace

namespace {

// The main checkout of the repo `dir` is in: from inside a linked worktree (`lol -w a`, then a
// worker's own), the one whose `.git` is the common dir, so worktrees never nest. A git dir kept
// elsewhere (`git init --separate-git-dir`) names no checkout, and git keeps no record of it (its
// worktree list names the git dir): lol's worktrees sit at <main>/.claude/worktrees/<name>, so
// the main checkout is the one above that whose git dir is the same. `dir` itself when git cannot
// say, or the repo has no such checkout (bare).
fs::path main_checkout(const fs::path& dir, const RunCommand& run) {
    // A path git names for `dir`, or nothing when git cannot say.
    const auto path_of = [&run](const fs::path& at,
                                std::string_view what) -> std::optional<fs::path> {
        auto found = rev_parse_path(run, at, what);
        return found ? std::move(*found) : std::nullopt;
    };
    const auto git_dir = path_of(dir, "--git-common-dir");
    if (!git_dir) {
        return dir;
    }
    if (git_dir->filename() == ".git") {
        return git_dir->parent_path();
    }
    const auto top = path_of(dir, "--show-toplevel");
    if (!top) {
        return dir;
    }
    std::error_code ec;
    for (auto at = *top; at.has_relative_path(); at = at.parent_path()) {
        if (at.filename() != "worktrees" || at.parent_path().filename() != ".claude") {
            continue;
        }
        const auto candidate = at.parent_path().parent_path();
        if (const auto theirs = path_of(candidate, "--git-common-dir");
            theirs && fs::equivalent(*theirs, *git_dir, ec)) {
            return candidate;
        }
    }
    return dir;
}

// Is `branch` merged work: commits of its own, all on the remote's base? Joining it would bring a
// landed PR back to life; it goes, and the name starts fresh. Defined with the pruning below.
bool merged_branch(const fs::path& root, const std::string& branch, const RunCommand& run);

// A worktree that exists, before its setup: the setup the project asks for, while it has not
// succeeded once (its marker is in the worktree's git dir).
struct Prepared {
    Worktree wt;
    fs::path marker;
    std::optional<SetupCommand> setup;
    // The submodules `git submodule status` shows not checked out now (`-`): before the setup, on
    // every open, so one a later revision adds, or one that failed before, is checked out too.
    std::vector<std::string> submodules;
};

// `git worktree add` leaves a submodule's directory empty: reads, greps and builds there would
// miss its code with no hint. Checked out like a clone would be, in the setup's time budget.
std::vector<std::string> submodule_argv(const fs::path& tree,
                                        const std::vector<std::string>& paths) {
    std::vector<std::string> argv{
        "git", "-C", tree.string(), "submodule", "update", "--init", "--recursive", "--"};
    argv.insert(argv.end(), paths.begin(), paths.end());
    return argv;
}

// The submodules of `tree` that are not checked out: `-<sha> <path>[ (<describe>)]` lines.
std::expected<std::vector<std::string>, Error> missing_submodules(const fs::path& tree,
                                                                  const RunCommand& run) {
    std::error_code ec;
    if (!fs::exists(tree / ".gitmodules", ec)) {
        return std::vector<std::string>{};
    }
    auto status = git_ok(run, tree, {"submodule", "status"});
    if (!status) {
        return std::unexpected(status.error());
    }
    std::vector<std::string> out;
    std::istringstream lines(*status);
    for (std::string line; std::getline(lines, line);) {
        const auto space = line.find(' ');
        if (!line.starts_with('-') || space == std::string::npos) {
            continue;
        }
        auto path = line.substr(space + 1);
        if (const auto described = path.rfind(" ("); described != std::string::npos) {
            path.resize(described);
        }
        out.push_back(std::move(path));
    }
    return out;
}

std::string submodules_failed(std::string_view why) {
    return std::format("its submodules could not be checked out ({}): their directories are empty "
                       "there; run `git submodule update --init --recursive` in it",
                       why);
}

// Drops git's record of the worktree at `path` when its directory is gone; nothing when git has
// none, or it is locked. The record alone: its admin dir under `<common>/worktrees/`, as
// `git worktree prune` would for that one. Never the checkout, so a drive mounted again meanwhile
// loses nothing (git then reports the worktree as broken; `git worktree repair` brings it back).
std::expected<void, Error>
drop_stale_record(const fs::path& repo_root, const fs::path& path, const RunCommand& run) {
    auto common = rev_parse_path(run, repo_root, "--git-common-dir");
    if (!common) {
        return std::unexpected(common.error());
    }
    const std::optional<fs::path> git_dir = std::move(*common);
    if (!git_dir) {
        return {};
    }
    std::error_code ec;
    const auto wanted = fs::weakly_canonical(path / ".git", ec);
    if (ec) {
        return {};
    }
    const auto records = *git_dir / "worktrees";
    for (fs::directory_iterator it(records, ec), end; !ec && it != end; it.increment(ec)) {
        const auto admin = it->path();
        auto text = read_if_exists(admin / "gitdir");
        if (!text || text->empty()) {
            continue;
        }
        std::error_code same_ec;
        if (fs::weakly_canonical(fs::path{std::string{trim(*text)}}, same_ec) != wanted ||
            same_ec) {
            continue;
        }
        if (fs::exists(admin / "locked", same_ec) || fs::exists(path, same_ec)) {
            return {}; // kept on purpose, or there after all: git says what stands in the way
        }
        fs::remove_all(admin, same_ec);
        if (same_ec) {
            return std::unexpected(Error{.exit = Exit::stopped,
                                         .message = std::format("cannot drop git's record {}: {}",
                                                                admin.string(),
                                                                same_ec.message()),
                                         .fix = {}});
        }
        return {};
    }
    return {};
}

std::expected<Prepared, Error>
prepare_worktree(const fs::path& start, std::string_view name, const RunCommand& run) {
    if (auto ok = check_worktree_name(name); !ok) {
        return std::unexpected(ok.error());
    }
    const auto repo_root = main_checkout(start, run);
    Worktree wt{.path = repo_root / ".claude" / "worktrees" / std::string{name},
                .branch = std::format("lol/{}", name),
                .created = false,
                .copied_env = {},
                .setup = std::nullopt,
                .note = {}};
    if (auto ok = exclude_lol_state(repo_root, run); !ok) {
        return std::unexpected(ok.error());
    }
    std::error_code ec;
    fs::create_directories(wt.path.parent_path(), ec);
    if (ec) {
        return std::unexpected(Error{
            .exit = Exit::stopped,
            .message =
                std::format("cannot create {}: {}", wt.path.parent_path().string(), ec.message()),
            .fix = {}});
    }
    auto creating = lock_dir(wt.path.parent_path()); // create-or-reuse and .env*, one at a time
    if (fs::exists(wt.path)) {
        if (auto ok = check_reusable(repo_root, wt, run); !ok) {
            return std::unexpected(ok.error());
        }
    } else {
        // A worktree removed by hand leaves git's record, which holds its branch: dropped first.
        // Only this one's: another whose directory is out of sight (a drive not mounted now) keeps
        // its record, which a repo-wide `git worktree prune` would drop.
        if (auto dropped = drop_stale_record(repo_root, wt.path, run); !dropped) {
            return std::unexpected(dropped.error());
        }
        auto branch =
            git(run, repo_root, {"rev-parse", "--verify", "--quiet", "refs/heads/" + wt.branch});
        if (!branch) {
            return std::unexpected(branch.error());
        }
        if (branch->exit == 0 && merged_branch(repo_root, wt.branch, run)) {
            if (auto dropped = git_ok(run, repo_root, {"branch", "-D", wt.branch}); !dropped) {
                return std::unexpected(dropped.error());
            }
            branch->exit = 1; // made again from HEAD below
        }
        const auto path = wt.path.string();
        auto added =
            branch->exit == 0
                ? git_ok(run, repo_root, {"worktree", "add", "--quiet", path, wt.branch})
                : git_ok(run, repo_root, {"worktree", "add", "--quiet", "-b", wt.branch, path});
        if (!added) {
            return std::unexpected(added.error());
        }
        wt.created = true;
    }
    auto copied = copy_env_files(repo_root, wt.path, run);
    if (!copied) {
        return std::unexpected(copied.error());
    }
    wt.copied_env = std::move(*copied);
    creating = {};
    // Setup runs until it has succeeded once: a failed setup leaves the checkout behind, and the
    // next `lol -w` for the name must not reuse it without its deps.
    auto found = rev_parse_path(run, wt.path, "--git-dir");
    if (!found) {
        return std::unexpected(found.error());
    }
    const std::optional<fs::path> git_dir = std::move(*found);
    if (!git_dir) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("cannot find the git dir of {}", wt.path.string()),
                  .fix = {}});
    }
    Prepared out{.wt = std::move(wt),
                 .marker = *git_dir / kSetupDone,
                 .setup = std::nullopt,
                 .submodules = {}};
    auto missing = missing_submodules(out.wt.path, run);
    if (!missing) {
        return std::unexpected(missing.error());
    }
    out.submodules = std::move(*missing);
    if (fs::exists(out.marker)) {
        return out;
    }
    const auto claude_md = out.wt.path / "CLAUDE.md";
    if (!fs::exists(claude_md)) {
        return out;
    }
    auto text = read_file(claude_md);
    if (!text) {
        return std::unexpected(text.error());
    }
    out.setup = setup_command(*text);
    if (out.setup) {
        out.wt.setup = out.setup->line;
    }
    return out;
}

Error setup_failed(const fs::path& tree, const SetupCommand& setup, std::string_view why) {
    return Error{
        .exit = Exit::stopped,
        .message = std::format("worktree setup `{}` failed: {}", setup.line, why),
        .fix = std::format(
            "cd {} && {} -c {}", shell_word(tree.string()), setup.shell, shell_word(setup.line))};
}

} // namespace

std::expected<Worktree, Error> ensure_worktree(const fs::path& repo_root,
                                               std::string_view name,
                                               const RunCommand& run,
                                               const RunCommand& setup_run) {
    auto prepared = prepare_worktree(repo_root, name, run);
    if (!prepared) {
        return std::unexpected(std::move(prepared.error()));
    }
    if (!prepared->submodules.empty()) {
        auto r =
            setup_run(submodule_argv(prepared->wt.path, prepared->submodules), prepared->wt.path);
        if (!r || r->exit != 0) {
            prepared->wt.note = submodules_failed(
                r ? std::string{trim(tail(r->err.empty() ? r->out : r->err, 300))} : r.error());
            log::warn("worktree {}: {}", prepared->wt.path.string(), prepared->wt.note);
        }
    }
    const auto& wanted = prepared->setup;
    if (!wanted) {
        return std::move(prepared->wt);
    }
    const SetupCommand setup = *wanted;
    // This worktree's own git dir is locked: another name never waits.
    const auto setting_up = lock_dir(prepared->marker.parent_path());
    if (fs::exists(prepared->marker)) { // set up while this start waited
        return std::move(prepared->wt);
    }
    const std::array<std::string, 3> argv{setup.shell, "-c", setup.line};
    auto r = setup_run(argv, prepared->wt.path);
    if (!r || r->exit != 0) {
        return std::unexpected(setup_failed(
            prepared->wt.path,
            setup,
            r ? std::string{trim(tail(r->err.empty() ? r->out : r->err))} : r.error()));
    }
    if (auto ok = append_lines(prepared->marker, {}, {setup.line}); !ok) {
        return std::unexpected(ok.error());
    }
    return std::move(prepared->wt);
}

// ---- pruning -----------------------------------------------------------------------------------

namespace {

constexpr std::string_view kTrash = ".trash";
// In the worktree's own git dir: the head it had when it went to the trash, and why it counted as
// merged then (`ancestor` or `forge`).
constexpr std::string_view kTrashed = "lol-trashed";

} // namespace

namespace {

struct Listed {
    fs::path path;
    std::string head;
    std::string branch; // without refs/heads/; empty = detached
};

std::expected<std::vector<Listed>, Error> list_worktrees(const fs::path& root,
                                                         const RunCommand& run) {
    auto out = git_ok(run, root, {"worktree", "list", "--porcelain"});
    if (!out) {
        return std::unexpected(out.error());
    }
    std::vector<Listed> listed;
    std::istringstream lines(*out);
    for (std::string line; std::getline(lines, line);) {
        if (line.starts_with("worktree ")) {
            listed.push_back(Listed{.path = fs::path{line.substr(9)}, .head = {}, .branch = {}});
        } else if (!listed.empty() && line.starts_with("HEAD ")) {
            listed.back().head = line.substr(5);
        } else if (!listed.empty() && line.starts_with("branch refs/heads/")) {
            listed.back().branch = line.substr(18);
        }
    }
    return listed;
}

// Every process's working directory that this user may see: a shell or an editor left inside a
// worktree can save there at any moment. Read once per prune, not once per worktree.
std::vector<fs::path> process_cwds() {
    std::vector<fs::path> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator("/proc", ec)) {
        const auto name = entry.path().filename().string();
        if (name.empty() ||
            !std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; })) {
            continue;
        }
        std::error_code link_ec;
        auto cwd = fs::read_symlink(entry.path() / "cwd", link_ec);
        if (!link_ec) { // else gone, or another user's: not ours to see
            out.push_back(std::move(cwd));
        }
    }
    return out;
}

bool any_inside(const std::vector<fs::path>& cwds, const fs::path& dir) {
    std::error_code ec;
    const auto real = fs::weakly_canonical(dir, ec);
    return !ec && std::ranges::any_of(cwds, [&](const fs::path& cwd) {
        const auto rel = cwd.lexically_relative(real);
        return !rel.empty() && *rel.begin() != ".."; // `..cache` is a name inside it
    });
}

bool same_bytes(const fs::path& a, const fs::path& b) {
    auto x = read_if_exists(a);
    auto y = read_if_exists(b);
    std::error_code ec;
    return x && y && fs::exists(b, ec) && *x == *y;
}

// CMake's and Ninja's own files at the top of a build tree: a configure or a build writes each.
constexpr std::array<std::string_view, 7> kBuildFiles{"CMakeCache.txt",
                                                      "build.ninja",
                                                      ".ninja_deps",
                                                      ".ninja_log",
                                                      "cmake_install.cmake",
                                                      "compile_commands.json",
                                                      "CTestTestfile.cmake"};

// What the build trees of one worktree make again, each tree's .ninja_log read once. A build tree
// is a directory holding CMakeCache.txt or build.ninja; a file outside one is made by nothing.
class BuildProducts {
public:
    explicit BuildProducts(fs::path tree) : tree_(std::move(tree)) {}

    // Is there evidence the worktree's file `rel` is made again by the nearest build tree above
    // it: an output its .ninja_log lists, or one of CMake's or Ninja's own files at its root? A
    // directory's name is no evidence: `Testing/notes.txt` may be someone's.
    bool made(const fs::path& rel) {
        std::error_code ec;
        for (auto dir = rel.parent_path();; dir = dir.parent_path()) {
            const auto at = tree_ / dir;
            if (fs::is_regular_file(at / "CMakeCache.txt", ec) ||
                fs::is_regular_file(at / "build.ninja", ec)) {
                const auto inside = dir.empty() ? rel : rel.lexically_relative(dir);
                const auto name = inside.generic_string();
                return std::ranges::find(kBuildFiles, name) != kBuildFiles.end() ||
                       outputs(dir).contains(name);
            }
            if (dir.empty()) {
                return false;
            }
        }
    }

private:
    // The outputs .ninja_log names (its 4th tab-separated field), relative to the build tree.
    const std::unordered_set<std::string>& outputs(const fs::path& dir) {
        auto [it, fresh] = logs_.try_emplace(dir);
        if (!fresh) {
            return it->second;
        }
        std::ifstream log(tree_ / dir / ".ninja_log");
        for (std::string line; std::getline(log, line);) {
            if (line.starts_with('#')) {
                continue;
            }
            std::string_view rest = line;
            for (int field = 0; field < 3 && rest.contains('\t'); ++field) {
                rest.remove_prefix(rest.find('\t') + 1);
            }
            const auto output = rest.substr(0, rest.find('\t'));
            if (!output.empty() && output.size() < rest.size()) { // a 5th field: a whole line
                it->second.insert(fs::path{output}.lexically_normal().generic_string());
            }
        }
        return it->second;
    }

    fs::path tree_;
    std::map<fs::path, std::unordered_set<std::string>> logs_;
};

// lol's own scratch (decision 004): its logs and leftovers, made again by the next run. Not what
// the guards moved to `kept/` so that it would not be lost.
bool lol_scratch(std::string_view rel) {
    return rel.starts_with("tmp/lol/") && !rel.starts_with("tmp/lol/kept/");
}

// Never let go, wherever it sits, scratch or build tree: a secret (`.env*`) or what the guards
// kept.
bool never_disposable(const fs::path& rel) {
    // Any component: a file under `.env.d/` is as secret as `.env` itself.
    return std::ranges::any_of(
               rel, [](const fs::path& part) { return part.string().starts_with(".env"); }) ||
           rel.generic_string().starts_with("tmp/lol/kept/");
}

bool proven(const fs::path& rel, BuildProducts& products) {
    return lol_scratch(rel.generic_string()) || products.made(rel);
}

// The first file in the ignored `rel` (a dir ends with '/') that nothing proves made again, or that
// must never go (an `.env*`, a kept file); `rel` itself when the walk fails part way; nullopt when
// every file in it is proven. Links are not followed. The one `.env*` that may go: the top-level
// one lol -w copied in, while the main checkout still has the same bytes.
std::optional<std::string> lost_ignored(const fs::path& tree,
                                        const fs::path& repo_root,
                                        std::string_view rel,
                                        BuildProducts& products) {
    if (!rel.contains('/') && rel.starts_with(".env") && tree != repo_root &&
        same_bytes(tree / std::string{rel}, repo_root / std::string{rel})) {
        return std::nullopt;
    }
    const auto lost = [&](const fs::path& file) {
        return never_disposable(file) || !proven(file, products);
    };
    if (!rel.ends_with('/')) {
        return lost(fs::path{rel}) ? std::optional<std::string>{rel} : std::nullopt;
    }
    std::error_code ec;
    for (fs::recursive_directory_iterator it(tree / std::string{rel}, ec), end; !ec && it != end;
         it.increment(ec)) {
        const bool dir = it->is_directory(ec) && !it->is_symlink(ec);
        if (ec) {
            break;
        }
        if (const auto file = it->path().lexically_relative(tree); !dir && lost(file)) {
            return file.generic_string();
        }
    }
    return ec ? std::optional<std::string>{rel} : std::nullopt;
}

bool is_merged_head(const PruneOptions& options, std::string_view head) {
    return std::ranges::any_of(options.merged_heads, [&](const std::string& h) {
        return h.size() >= 7 && head.starts_with(h);
    });
}

// The base `merged` is checked against: the option, else the remote's HEAD.
std::optional<std::string>
base_ref(const fs::path& root, const PruneOptions& options, const RunCommand& run) {
    if (!options.base.empty()) {
        return options.base;
    }
    auto r = git(run, root, {"rev-parse", "--abbrev-ref", "origin/HEAD"});
    if (r && r->exit == 0 && !trim(r->out).empty()) {
        return std::string{trim(r->out)};
    }
    // A clone sets origin/HEAD; a remote added by hand may not: its main or master then.
    for (const auto* guess : {"origin/main", "origin/master"}) {
        auto g = git(run, root, {"rev-parse", "--verify", "--quiet", guess});
        if (g && g->exit == 0) {
            return std::string{guess};
        }
    }
    return std::nullopt;
}

// The exclusive flock of a worktree's directory, when no live agent holds its shared one (the
// Worktrees lease): held while the worktree is moved, so no agent opens it meanwhile. nullopt =
// a live agent holds it. A directory that cannot be locked (NFS) counts as free: the other checks
// still apply.
std::optional<tools::UniqueFd> lock_unless_live(const fs::path& dir) {
    tools::UniqueFd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (fd.get() < 0) {
        return fd;
    }
    int locked = ::flock(fd.get(), LOCK_EX | LOCK_NB);
    while (locked != 0 && errno == EINTR) {
        locked = ::flock(fd.get(), LOCK_EX | LOCK_NB);
    }
    if (locked != 0 && errno == EWOULDBLOCK) {
        return std::nullopt;
    }
    return fd;
}

// Did the branch ever get a commit of its own? Its reflog has the creation, then one entry per
// commit, merge or reset: a single entry is a branch made and never worked on, whose head is an
// ancestor of the base only because it was cut from it.
bool has_own_commits(const fs::path& tree, const std::string& branch, const RunCommand& run) {
    auto log = git(run, tree, {"reflog", "show", "--format=%H", "refs/heads/" + branch});
    if (!log || log->exit != 0) {
        return false; // no reflog to tell: kept
    }
    return std::ranges::count(log->out, '\n') >= 2;
}

bool merged_branch(const fs::path& root, const std::string& branch, const RunCommand& run) {
    const auto base = base_ref(root, PruneOptions{}, run);
    if (!base) {
        return false; // nothing to tell merged by: joined, as before
    }
    auto r = git(run, root, {"merge-base", "--is-ancestor", "refs/heads/" + branch, *base});
    return r && r->exit == 0 && has_own_commits(root, branch, run);
}

// What removing the worktree at `tree` would lose: the first changed, untracked or ignored path
// nothing proves made again; nullopt = nothing.
std::expected<std::optional<std::string>, Error>
lost_with(const fs::path& repo_root, const fs::path& tree, const RunCommand& run) {
    // -z: raw paths; --ignored: what git ignores is listed too, each ignored dir once.
    auto status = git_ok(run, tree, {"status", "--porcelain", "-z", "--ignored"});
    if (!status) {
        return std::unexpected(status.error());
    }
    BuildProducts products{tree};
    std::string_view rest = *status;
    while (!rest.empty()) {
        const auto record = rest.substr(0, rest.find('\0'));
        rest.remove_prefix(std::min(rest.size(), record.size() + 1));
        if (record.size() < 4) {
            continue;
        }
        const auto code = record.substr(0, 2);
        const auto rel = record.substr(3);
        if (code[0] == 'R' || code[0] == 'C') {
            rest.remove_prefix(std::min(rest.size(), rest.find('\0') + 1)); // the old side
        }
        if (code == "!!") {
            if (const auto lost = lost_ignored(tree, repo_root, rel, products)) {
                return std::optional<std::string>{std::format("ignored {} would be lost", *lost)};
            }
            continue;
        }
        const auto* what = code == "??" ? "untracked" : "changed";
        return std::optional<std::string>{std::format("{} {} would be lost", what, rel)};
    }
    return std::optional<std::string>{};
}

// Why `wt` must stay; nullopt = nothing in it is lost by removing it. `cwds`: process_cwds().
// `merged_how`, when given, says why it counted as merged: `ancestor` or `forge`.
std::expected<std::optional<std::string>, Error> keep_reason(const fs::path& repo_root,
                                                             const Listed& wt,
                                                             const std::optional<std::string>& base,
                                                             const PruneOptions& options,
                                                             const std::vector<fs::path>& cwds,
                                                             const RunCommand& run,
                                                             std::string_view* merged_how) {
    if (wt.branch.empty()) {
        return std::optional<std::string>{"a detached HEAD: its commits may be on no branch"};
    }
    if (options.in_use && options.in_use(wt.path)) {
        return std::optional<std::string>{"a live session holds it"};
    }
    if (any_inside(cwds, wt.path)) {
        return std::optional<std::string>{"a process is running inside it"};
    }
    bool ancestor = false;
    if (base) {
        auto r = git(run, repo_root, {"merge-base", "--is-ancestor", wt.head, *base});
        if (!r) {
            return std::unexpected(r.error());
        }
        ancestor = r->exit == 0;
    }
    const bool forge = is_merged_head(options, wt.head);
    if (!ancestor && !forge) {
        return std::optional<std::string>{
            std::format("{} is not merged{}", wt.branch, base ? " into " + *base : "")};
    }
    if (!forge && !has_own_commits(wt.path, wt.branch, run)) {
        return std::optional<std::string>{std::format(
            "{} has no commits of its own yet: work not started is not merged", wt.branch)};
    }
    if (merged_how != nullptr) {
        *merged_how = ancestor ? "ancestor" : "forge";
    }
    return lost_with(repo_root, wt.path, run);
}

// The git dir of a worktree (.git/worktrees/<id>), where its trash record lives.
std::expected<fs::path, Error> own_git_dir(const fs::path& tree, const RunCommand& run) {
    auto found = rev_parse_path(run, tree, "--git-dir");
    if (!found) {
        return std::unexpected(found.error());
    }
    if (auto dir = std::move(*found)) {
        return std::move(*dir);
    }
    return std::unexpected(Error{.exit = Exit::stopped,
                                 .message = std::format("{} is not a worktree", tree.string()),
                                 .fix = {}});
}

// Why git will neither move nor remove `tree` unforced: a submodule checked out in it. nullopt
// = none. Said up front, so the worktree stays with a reason a person can act on; lol never
// forces the removal (that would take the submodules' own changes and ignored files with it).
std::expected<std::optional<std::string>, Error> submodules_in(const fs::path& tree,
                                                               const RunCommand& run) {
    std::error_code ec;
    if (!fs::exists(tree / ".gitmodules", ec)) {
        return std::optional<std::string>{};
    }
    auto status = git_ok(run, tree, {"submodule", "status"});
    if (!status) {
        return std::unexpected(status.error());
    }
    std::istringstream lines(*status);
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.front() != '-') { // '-' = not checked out
            return std::optional<std::string>{std::format(
                "its submodules are checked out, and git moves or removes no such worktree: "
                "check them, then `git worktree remove --force {}`",
                shell_word(tree.string()))};
        }
    }
    return std::optional<std::string>{};
}

std::optional<std::chrono::system_clock::time_point> trashed_at(std::string_view name) {
    const auto dash = name.find('-');
    std::int64_t secs = 0;
    const auto digits = name.substr(0, dash);
    if (dash == std::string_view::npos || digits.empty() ||
        !std::ranges::all_of(digits, [](char c) { return c >= '0' && c <= '9'; })) {
        return std::nullopt;
    }
    for (const char c : digits) {
        secs = secs * 10 + (c - '0');
    }
    return std::chrono::system_clock::time_point{std::chrono::seconds{secs}};
}

} // namespace

namespace {

// What one prune pass knows of the repo.
struct PruneScope {
    fs::path root; // real path: git names worktrees by theirs
    fs::path trash;
    std::optional<std::string> base;
    std::vector<fs::path> cwds; // process_cwds()
    const PruneOptions& options;
    const RunCommand& run;
};

// What any process, of any user, could still change under `dir` through: an open fd, its working
// directory, or a file mapping (`/proc/<pid>/{fd,cwd,maps}` under `proc`), but `skip`, this
// process's own lock on it. The first such hold; else, when a process could not be looked into
// (another user's, or a non-dumpable one: EACCES, EPERM), that: the scan is inconclusive and the
// caller keeps the worktree. nullopt = nothing can write there. A process that exits meanwhile
// holds nothing.
std::optional<std::string>
held_inside(const fs::path& dir, const fs::path& proc, int skip, bool unreadable_keeps = true) {
    const auto inside = [&dir](std::string_view p) {
        const auto rel = fs::path{p}.lexically_relative(dir);
        return !rel.empty() && *rel.begin() != "..";
    };
    const auto denied = [](const std::error_code& ec) {
        return ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted;
    };
    const auto self = std::to_string(::getpid());
    const auto skipped = std::to_string(skip);
    std::optional<std::string> unreadable;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(proc, ec)) {
        const auto pid = entry.path().filename().string();
        if (pid.empty() || !std::ranges::all_of(pid, [](char c) { return c >= '0' && c <= '9'; })) {
            continue;
        }
        // Every process, whoever runs it: a root editor can hold an ignored file of this user's
        // open too. One that cannot be looked into makes the scan inconclusive.
        const auto cannot = [&](std::string_view what, const std::error_code& why) {
            if (denied(why) && !unreadable) {
                unreadable = std::format(
                    "process {} cannot be looked into ({}: {}): what it holds is unknown",
                    pid,
                    what,
                    why.message());
            }
        };
        std::error_code cwd_ec;
        if (auto cwd = fs::read_symlink(entry.path() / "cwd", cwd_ec);
            !cwd_ec && inside(cwd.native())) {
            return std::format("process {} works in {}", pid, cwd.string());
        }
        cannot("cwd", cwd_ec);
        std::error_code fd_ec;
        for (fs::directory_iterator fd(entry.path() / "fd", fd_ec), end; !fd_ec && fd != end;
             fd.increment(fd_ec)) {
            if (pid == self && fd->path().filename() == skipped) {
                continue;
            }
            std::error_code one_ec;
            if (auto open = fs::read_symlink(fd->path(), one_ec);
                !one_ec && inside(open.native())) {
                return std::format("process {} has {} open", pid, open.string());
            }
            cannot("fd", one_ec);
        }
        cannot("fd", fd_ec);
        // A mapping outlives the fd it was made from: a shared one still writes the file.
        const tools::UniqueFd maps(::open((entry.path() / "maps").c_str(), O_RDONLY | O_CLOEXEC));
        if (maps.get() < 0) {
            cannot("maps", {errno, std::generic_category()});
            continue;
        }
        std::string text;
        std::array<char, std::size_t{16} * 1024> buf{};
        while (true) {
            const auto got = ::read(maps.get(), buf.data(), buf.size());
            if (got < 0 && errno == EINTR) {
                continue;
            }
            if (got < 0) {
                cannot("maps", {errno, std::generic_category()});
            }
            if (got <= 0) {
                break;
            }
            text.append(buf.data(), static_cast<std::size_t>(got));
        }
        for (const auto line : std::views::split(std::string_view{text}, '\n')) {
            const std::string_view l{line};
            const auto path = l.substr(std::min(l.size(), l.find('/')));
            if (!path.empty() && inside(path.substr(0, path.rfind(" (deleted)")))) {
                return std::format("process {} maps {}", pid, path);
            }
        }
    }
    if (ec) {
        return std::format("{} cannot be read: {}", proc.string(), ec.message());
    }
    return unreadable_keeps ? unreadable : std::nullopt;
}

// Moves a worktree that is safe to lose into the trash: its new path, or why it stays.
std::expected<fs::path, std::string> quarantine(const PruneScope& at, const Listed& wt) {
    const auto held = lock_unless_live(wt.path);
    if (!held) {
        return std::unexpected("a live agent holds it");
    }
    std::string_view how;
    auto why = keep_reason(at.root, wt, at.base, at.options, at.cwds, at.run, &how);
    if (!why) {
        return std::unexpected(why.error().message);
    }
    if (auto reason = std::move(*why)) {
        return std::unexpected(std::move(*reason));
    }
    auto pinned = submodules_in(wt.path, at.run);
    if (!pinned) {
        return std::unexpected(pinned.error().message);
    }
    if (auto reason = std::move(*pinned)) {
        return std::unexpected(std::move(*reason));
    }
    auto git_dir = own_git_dir(wt.path, at.run);
    if (!git_dir) {
        return std::unexpected(git_dir.error().message);
    }
    std::error_code ec;
    fs::create_directories(at.trash, ec);
    if (ec) {
        return std::unexpected(
            std::format("cannot create {}: {}", at.trash.string(), ec.message()));
    }
    const auto secs =
        std::chrono::duration_cast<std::chrono::seconds>(at.options.now.time_since_epoch()).count();
    const auto to = at.trash / std::format("{}-{}", secs, wt.path.filename().string());
    // `worktree move` keeps git's record of it: `git worktree move` back restores it whole.
    if (auto moved = git_ok(at.run, at.root, {"worktree", "move", wt.path.string(), to.string()});
        !moved) {
        return std::unexpected(moved.error().message); // another prune may have moved it first
    }
    // Written once it is ours in the trash; without it, it is never removed, only kept (and the
    // report says so).
    std::ofstream record(*git_dir / kTrashed, std::ios::trunc);
    record << wt.head << '\n' << how << '\n';
    record.close();
    if (!record) {
        return std::unexpected(std::format("moved to {}, but its trash record could not be written "
                                           "to {}: it stays there until removed by hand",
                                           to.string(),
                                           (*git_dir / kTrashed).string()));
    }
    // Its name is free again: a new `lol -w <name>` starts a fresh lol/<name>, while the trashed
    // one keeps its work, and its reflog, on lol/trash/<secs>-<name>.
    if (const auto name = wt.path.filename().string(); wt.branch == "lol/" + name) {
        if (auto renamed =
                git_ok(at.run,
                       at.root,
                       {"branch", "-m", wt.branch, std::format("lol/trash/{}-{}", secs, name)});
            !renamed) {
            log::warn("worktrees: {}", renamed.error().message);
        }
    }
    return to;
}

// Removes a worktree whose time in the trash is up, once every check passes again on what is
// there now; why it stays otherwise.
std::expected<void, std::string> remove_trashed(const PruneScope& at, const Listed& wt) {
    const auto held = lock_unless_live(wt.path);
    if (!held) {
        return std::unexpected("a live agent holds it");
    }
    auto git_dir = own_git_dir(wt.path, at.run);
    if (!git_dir) {
        return std::unexpected(git_dir.error().message);
    }
    auto record = read_if_exists(*git_dir / kTrashed);
    if (!record) {
        return std::unexpected(record.error().message);
    }
    std::string_view rest = *record;
    const auto head = trim(rest.substr(0, rest.find('\n')));
    const auto how =
        rest.contains('\n') ? trim(rest.substr(rest.find('\n') + 1)) : std::string_view{};
    if (head != wt.head) {
        return std::unexpected("its head moved while it was in the trash");
    }
    // A forge merge was seen once; the head that merged is the head still there.
    auto again = at.options;
    if (how == "forge") {
        again.merged_heads.emplace(head);
    }
    // Out of reach first: renamed in one step (git keeps its record), the old path no longer
    // opens anything. What can still write there holds an fd, a mapping or works inside it:
    // looked for, and with none (and no process of this user it could not look into), nothing
    // changes it after the check below.
    const auto trashed = wt.path.filename().string();
    Listed gone = wt;
    gone.path = at.trash / std::format("deleting-{}", trashed);
    if (auto moved =
            git_ok(at.run, at.root, {"worktree", "move", wt.path.string(), gone.path.string()});
        !moved) {
        return std::unexpected(moved.error().message);
    }
    const auto put_back = [&](std::string why) -> std::expected<void, std::string> {
        if (auto back =
                git_ok(at.run, at.root, {"worktree", "move", gone.path.string(), wt.path.string()});
            !back) {
            why += std::format("; and it could not be moved back from {}: {}",
                               gone.path.string(),
                               back.error().message);
        }
        return std::unexpected(std::move(why));
    };
    if (auto busy = held_inside(gone.path, at.options.proc, held->get())) {
        return put_back(std::move(*busy));
    }
    auto why = keep_reason(at.root, gone, at.base, again, at.cwds, at.run, nullptr);
    if (!why) {
        return put_back(why.error().message);
    }
    if (auto reason = std::move(*why)) {
        return put_back(std::move(*reason));
    }
    // No --force: should anything have appeared since the check, git refuses and it stays.
    if (auto removed = git_ok(at.run, at.root, {"worktree", "remove", gone.path.string()});
        !removed) {
        return put_back(removed.error().message);
    }
    // Its content is on the remote (merged): the branch would only resurrect it for a new
    // worktree of the same name. Only lol's own: a branch the user switched it to stays.
    if (wt.branch.starts_with("lol/")) {
        if (auto dropped = git_ok(at.run, at.root, {"branch", "-D", wt.branch}); !dropped) {
            log::warn("worktrees: {}", dropped.error().message);
        }
    }
    return {};
}

} // namespace

std::expected<PruneReport, Error>
prune_worktrees(const fs::path& repo_root, const PruneOptions& options, const RunCommand& run) {
    std::error_code ec;
    auto root = fs::weakly_canonical(main_checkout(repo_root, run), ec);
    if (ec) {
        root = repo_root;
    }
    auto listed = list_worktrees(root, run);
    if (!listed) {
        return std::unexpected(listed.error());
    }
    const auto home = root / ".claude" / "worktrees";
    const PruneScope at{.root = root,
                        .trash = home / std::string{kTrash},
                        .base = base_ref(root, options, run),
                        .cwds = process_cwds(),
                        .options = options,
                        .run = run};
    // A failure on one worktree (git refused, another prune moved it first, a stop request) keeps
    // that one and goes on: the report says why.
    PruneReport report;
    for (const auto& wt : *listed) {
        const auto rel = wt.path.lexically_relative(home);
        if (rel.empty() || rel.native().starts_with("..") ||
            std::distance(rel.begin(), rel.end()) != 1 || rel.native().starts_with(".")) {
            continue; // the main checkout, a worktree elsewhere, or one already in the trash
        }
        if (auto moved = quarantine(at, wt)) {
            report.quarantined.push_back(std::move(*moved));
        } else {
            report.kept.emplace_back(wt.path, std::move(moved.error()));
        }
    }
    for (const auto& wt : *listed) {
        const auto when = trashed_at(wt.path.filename().string());
        if (wt.path.parent_path() != at.trash || !when || options.now - *when < kTrashFor) {
            continue;
        }
        if (auto gone = remove_trashed(at, wt)) {
            report.removed.push_back(wt.path);
        } else {
            report.kept.emplace_back(wt.path, std::move(gone.error()));
        }
    }
    return report;
}

std::expected<void, std::string> discard_unused(const fs::path& tree, const RunCommand& run) {
    const auto held = lock_unless_live(tree);
    if (!held) {
        return std::unexpected("a live agent holds it");
    }
    const auto root = main_checkout(tree, run);
    auto branch = git_ok(run, tree, {"branch", "--show-current"});
    if (!branch) {
        return std::unexpected(branch.error().message);
    }
    const std::string name{trim(*branch)};
    if (name != "lol/" + tree.filename().string()) {
        return std::unexpected(std::format("it is on {}, not lol's own branch",
                                           name.empty() ? std::string{"a detached HEAD"} : name));
    }
    if (has_own_commits(tree, name, run)) {
        return std::unexpected(std::format("{} has commits of its own", name));
    }
    if (any_inside(process_cwds(), tree)) {
        return std::unexpected("a process is running inside it");
    }
    auto lost = lost_with(root, tree, run);
    if (!lost) {
        return std::unexpected(lost.error().message);
    }
    if (auto& reason = *lost; reason) {
        return std::unexpected(std::move(*reason));
    }
    auto pinned = submodules_in(tree, run);
    if (!pinned) {
        return std::unexpected(pinned.error().message);
    }
    if (auto& reason = *pinned; reason) {
        return std::unexpected(std::move(*reason));
    }
    // Out of reach, then checked again: git's unforced removal still deletes ignored files, so an
    // ignored `.env` written after the check above would go with it. Renamed in one step (git keeps
    // its record), the old path opens nothing new; what was written before is seen below.
    const auto trash = tree.parent_path() / std::string{kTrash};
    std::error_code ec;
    fs::create_directories(trash, ec);
    if (ec) {
        return std::unexpected(std::format("cannot create {}: {}", trash.string(), ec.message()));
    }
    const auto gone = trash / std::format("discarding-{}", tree.filename().string());
    if (auto moved = git_ok(run, root, {"worktree", "move", tree.string(), gone.string()});
        !moved) {
        return std::unexpected(moved.error().message);
    }
    const auto put_back = [&](std::string why) -> std::expected<void, std::string> {
        if (auto back = git_ok(run, root, {"worktree", "move", gone.string(), tree.string()});
            !back) {
            why += std::format("; and it could not be moved back from {}: {}",
                               gone.string(),
                               back.error().message);
        }
        return std::unexpected(std::move(why));
    };
    // What was opened in it before the move can still write there: a process of this user's with
    // an fd, a working directory or a mapping inside keeps it. One that cannot be looked into
    // (another user's, root's, a non-dumpable agent) is no reason here, unlike for the trash: no
    // other user can write in a worktree lol made for a worker a moment ago, and counting them
    // would keep every unused worktree on any machine.
    if (auto busy = held_inside(gone, "/proc", held->get(), false)) {
        return put_back(std::move(*busy));
    }
    auto again = lost_with(root, gone, run);
    if (!again) {
        return put_back(again.error().message);
    }
    if (auto& reason = *again; reason) {
        return put_back(std::move(*reason));
    }
    // No --force: should anything else have appeared, git refuses and it stays.
    if (auto removed = git_ok(run, root, {"worktree", "remove", gone.string()}); !removed) {
        return put_back(removed.error().message);
    }
    if (auto dropped = git_ok(run, root, {"branch", "-D", name}); !dropped) {
        return std::unexpected(dropped.error().message);
    }
    return {};
}

// ---- stacked branches --------------------------------------------------------------------------

namespace {

// An ignored file of `tree` that merging `incoming` would overwrite: a path the incoming side
// adds that is, or lies under, an ignored path here. nullopt = none.
std::expected<std::optional<std::string>, Error>
ignored_overwritten(const fs::path& tree, const std::string& incoming, const RunCommand& run) {
    // --no-renames: a file the base renames onto an ignored path is an add of that path here.
    auto added =
        git_ok(run,
               tree,
               {"diff", "--name-only", "-z", "--no-renames", "--diff-filter=A", "HEAD", incoming});
    if (!added) {
        return std::unexpected(added.error());
    }
    if (added->empty()) {
        return std::optional<std::string>{};
    }
    // --directory: an ignored directory once (with its '/'), not every file in it.
    auto ignored =
        git_ok(run,
               tree,
               {"ls-files", "-z", "--others", "--ignored", "--exclude-standard", "--directory"});
    if (!ignored) {
        return std::unexpected(ignored.error());
    }
    std::unordered_set<std::string_view> here;
    for (const auto part : std::views::split(std::string_view{*ignored}, '\0')) {
        if (const std::string_view p{part}; !p.empty()) {
            here.insert(p);
        }
    }
    // Each added path, then each of its directories (`a/`, `a/b/`), looked up: no pair compared.
    for (const auto part : std::views::split(std::string_view{*added}, '\0')) {
        const std::string_view path{part};
        if (here.contains(path)) {
            return std::optional<std::string>{std::string{path}};
        }
        for (auto slash = path.find('/'); slash != std::string_view::npos;
             slash = path.find('/', slash + 1)) {
            if (here.contains(path.substr(0, slash + 1))) {
                return std::optional<std::string>{std::string{path}};
            }
        }
    }
    return std::optional<std::string>{};
}

} // namespace

std::expected<Restacked, Error> restack_worktree(const fs::path& tree,
                                                 std::string_view base,
                                                 std::string_view merged_head,
                                                 const RunCommand& run) {
    const std::string head{merged_head};
    auto on_it = git(run, tree, {"merge-base", "--is-ancestor", head, "HEAD"});
    if (!on_it) {
        return std::unexpected(on_it.error());
    }
    auto at = git_ok(run, tree, {"rev-parse", "HEAD"});
    if (!at) {
        return std::unexpected(at.error());
    }
    const auto tip = std::string{trim(*at)};
    if (on_it->exit != 0 || tip.starts_with(head)) {
        return Restacked::not_stacked; // not built on it, or it is the merged branch itself
    }
    auto dirty = git_ok(run, tree, {"status", "--porcelain", "--untracked-files=no"});
    if (!dirty) {
        return std::unexpected(dirty.error());
    }
    if (!trim(*dirty).empty()) {
        return std::unexpected(Error{
            .exit = Exit::stopped,
            .message =
                std::format("{} has uncommitted changes: {} not merged in", tree.string(), base),
            .fix = "commit them, then merge the base"});
    }
    std::string incoming{base};
    auto remote = git(run, tree, {"remote", "get-url", "origin"});
    if (remote && remote->exit == 0) {
        // Into an explicit tracking ref: a single-branch clone fetches `main` without one.
        incoming = std::format("refs/remotes/origin/{}", base);
        if (auto fetched = git_ok(
                run,
                tree,
                {"fetch", "--quiet", "origin", std::format("+refs/heads/{}:{}", base, incoming)});
            !fetched) {
            return std::unexpected(fetched.error());
        }
    }
    // git overwrites an ignored file with one the base starts to track: an `.env` would be lost.
    auto clash = ignored_overwritten(tree, incoming, run);
    if (!clash) {
        return std::unexpected(clash.error());
    }
    if (const std::optional<std::string>& lost = *clash; lost.has_value()) {
        const auto& path = lost.value();
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("{} has an ignored {} that {} now tracks: not merged in",
                                         tree.string(),
                                         path,
                                         base),
                  .fix = std::format("move {} aside, then merge {}", path, incoming)});
    }
    // A merge, never a rebase: the branch is pushed and its PR open, and a rewrite would need a
    // force-push. After a squash merge both sides made the same change, which git merges cleanly.
    auto merged = git(run, tree, {"merge", "--no-edit", "--quiet", incoming});
    if (!merged) {
        return std::unexpected(merged.error());
    }
    if (merged->exit == 0) {
        return Restacked::merged;
    }
    if (auto aborted = git(run, tree, {"merge", "--abort"}); !aborted || aborted->exit != 0) {
        log::warn("worktrees: `git merge --abort` in {} failed", tree.string());
    }
    return std::unexpected(Error{
        .exit = Exit::stopped,
        .message = std::format("{} conflicts with {}: left as it was", tree.string(), incoming),
        .fix = std::format("git -C {} merge {}", shell_word(tree.string()), incoming)});
}

std::optional<tools::UniqueFd> hold_live(const fs::path& dir) {
    tools::UniqueFd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (fd.get() < 0) {
        return std::nullopt;
    }
    int locked = ::flock(fd.get(), LOCK_SH); // a prune holds LOCK_EX only while it moves one
    while (locked != 0 && errno == EINTR) {
        locked = ::flock(fd.get(), LOCK_SH);
    }
    if (locked != 0) { // NFS: no lock to take; the other checks of a prune still apply
        log::warn(
            "worktrees: cannot lock {}: {}", dir.string(), std::generic_category().message(errno));
    }
    // The lock is on the directory found at the path: one moved away meanwhile is not this one.
    struct stat held{};
    struct stat there{};
    if (::fstat(fd.get(), &held) != 0 || ::stat(dir.c_str(), &there) != 0 ||
        held.st_dev != there.st_dev || held.st_ino != there.st_ino) {
        return std::nullopt;
    }
    return fd;
}

namespace {

std::string flat(const Error& e) {
    return e.fix.empty() ? e.message : std::format("{} ({})", e.message, e.fix);
}

// The worktree made ready to use, and the shared flock of its directory that marks it live: the
// lock is taken on the directory found at the path, so one moved away meanwhile is opened again.
struct Opened {
    Prepared prepared;
    std::shared_ptr<tools::UniqueFd> live;
};

std::expected<Opened, std::string>
open_locked(const fs::path& root, const std::string& name, const RunCommand& run) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        auto prepared = prepare_worktree(root, name, run);
        if (!prepared) {
            return std::unexpected(flat(prepared.error()));
        }
        if (auto held = hold_live(prepared->wt.path)) {
            return Opened{.prepared = std::move(*prepared),
                          .live = std::make_shared<tools::UniqueFd>(std::move(*held))};
        } // pruned between the two: made again
    }
    return std::unexpected(
        std::format("{} kept being moved away while it was opened: is another lol pruning it?",
                    (root / ".claude" / "worktrees" / name).string()));
}

template <typename F>
auto on_pool(const boost::asio::any_io_executor& pool, F f)
    -> boost::asio::awaitable<std::invoke_result_t<F&>> {
    namespace asio = boost::asio;
    co_return co_await asio::co_spawn(
        asio::make_strand(pool),
        [](F job) -> asio::awaitable<std::invoke_result_t<F&>> { co_return job(); }(std::move(f)),
        asio::use_awaitable);
}

} // namespace

boost::asio::awaitable<std::expected<agent::Worktrees::Lease, std::string>>
GitWorktrees::open(std::string name) {
    namespace asio = boost::asio;
    auto opened = co_await on_pool(
        blocking_, [root = repo_root_, n = name, run = run_] { return open_locked(root, n, run); });
    if (!opened) {
        co_return std::unexpected(std::move(opened.error()));
    }
    auto& p = opened->prepared;
    std::string note;
    if (!p.submodules.empty()) {
        tools::SpawnSpec spec;
        spec.argv = submodule_argv(p.wt.path, p.submodules);
        spec.cwd = p.wt.path;
        spec.env = tools::child_environment(env_);
        spec.separate_stderr = true;
        auto r = co_await tools::run_command(std::move(spec), kSetupOutput, kSetupTimeout);
        if (!r || r->exit_code != 0) {
            note = submodules_failed(
                r ? std::string{trim(tail(r->err.empty() ? r->out : r->err, 300))} : r.error());
        }
    }
    if (p.setup) {
        const SetupCommand setup = *p.setup;
        // The project's setup (an install, a build) is heavy work: it waits for a heavy slot like
        // a build does, and runs as a child of the io thread, not on a blocked pool thread.
        std::unique_ptr<tools::HeavyLease> slot;
        if (heavy_ != nullptr) {
            auto got = co_await heavy_->acquire(std::format("worktree setup {}", name));
            if (!got) {
                co_return std::unexpected(std::move(got.error()));
            }
            slot = std::move(*got);
        }
        // Serialised with a `lol -w` of the same name, which holds the git dir's lock while it
        // sets up: polled, so no thread waits on it.
        tools::UniqueFd guard(
            ::open(p.marker.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        asio::steady_timer pause(co_await asio::this_coro::executor);
        while (guard.get() >= 0 && ::flock(guard.get(), LOCK_EX | LOCK_NB) != 0 &&
               (errno == EWOULDBLOCK || errno == EINTR)) {
            pause.expires_after(std::chrono::milliseconds{200});
            co_await pause.async_wait(asio::use_awaitable);
        }
        if (!fs::exists(p.marker)) {
            tools::SpawnSpec spec;
            spec.argv = {setup.shell, "-c", setup.line};
            spec.cwd = p.wt.path;
            spec.env = tools::child_environment(env_);
            spec.separate_stderr = true;
            auto r = co_await tools::run_command(std::move(spec), kSetupOutput, kSetupTimeout);
            if (!r || r->exit_code != 0) {
                co_return std::unexpected(flat(setup_failed(
                    p.wt.path,
                    setup,
                    r ? std::string{trim(tail(r->err.empty() ? r->out : r->err))} : r.error())));
            }
            if (auto ok = append_lines(p.marker, {}, {setup.line}); !ok) {
                co_return std::unexpected(flat(ok.error()));
            }
        }
    }
    co_return agent::Worktrees::Lease{
        .path = std::move(p.wt.path), .hold = std::move(opened->live), .note = std::move(note)};
}

boost::asio::awaitable<std::expected<void, std::string>> GitWorktrees::discard(fs::path tree) {
    co_return co_await on_pool(
        blocking_, [t = std::move(tree), run = run_] { return discard_unused(t, run); });
}

boost::asio::awaitable<std::expected<std::string, std::string>>
GitWorktrees::restack(fs::path tree, std::string base, std::string merged_head) {
    namespace asio = boost::asio;
    co_return co_await asio::co_spawn(
        asio::make_strand(blocking_),
        [](fs::path t, std::string b, std::string h, RunCommand run)
            -> asio::awaitable<std::expected<std::string, std::string>> {
            auto done = restack_worktree(t, b, h, run);
            if (!done) {
                co_return std::unexpected(done.error().message);
            }
            switch (*done) {
            case Restacked::not_stacked:
                co_return std::string{"not stacked on it: nothing to do"};
            case Restacked::merged:
                co_return std::format("{} merged in", b);
            }
            co_return std::string{};
        }(std::move(tree), std::move(base), std::move(merged_head), run_),
        asio::use_awaitable);
}

} // namespace lol::app
