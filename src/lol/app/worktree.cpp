#include "lol/app/worktree.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMaxName = 64;

// One lol at a time creates, moves or removes this repo's worktrees and their branches. Held
// until destruction; the kernel drops it when lol dies.
class WorktreeLock {
public:
    // Waits for the holder, which runs a few git commands.
    static std::expected<WorktreeLock, Error> acquire(const fs::path& git_dir) {
        const auto path = git_dir / "lol-worktrees.lock";
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open(2) with a mode
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        int locked = fd < 0 ? -1 : 0;
        if (fd >= 0) {
            do {
                locked = ::flock(fd, LOCK_EX);
            } while (locked != 0 && errno == EINTR);
        }
        if (locked != 0) {
            const auto why = std::generic_category().message(errno);
            if (fd >= 0) {
                ::close(fd);
            }
            return std::unexpected(
                Error{.exit = Exit::stopped,
                      .message = std::format("cannot lock {}: {}", path.string(), why),
                      .fix = {}});
        }
        return WorktreeLock{fd};
    }

    WorktreeLock(WorktreeLock&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

    WorktreeLock(const WorktreeLock&) = delete;
    WorktreeLock& operator=(const WorktreeLock&) = delete;
    WorktreeLock& operator=(WorktreeLock&&) = delete;

    ~WorktreeLock() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

private:
    explicit WorktreeLock(int fd) noexcept : fd_(fd) {}

    int fd_;
};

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

// The worktree lock of the repository `dir` is in.
std::expected<WorktreeLock, Error> lock_worktrees(const RunCommand& run, const fs::path& dir) {
    auto common = rev_parse_path(run, dir, "--git-common-dir");
    if (!common) {
        return std::unexpected(common.error());
    }
    const std::optional<fs::path> git_dir = std::move(*common);
    if (!git_dir) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("{} is not a git repository", dir.string()),
                  .fix = {}});
    }
    return WorktreeLock::acquire(*git_dir);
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
    auto common = rev_parse_path(run, root, "--git-common-dir");
    if (!common) {
        return std::unexpected(common.error());
    }
    const std::optional<fs::path> git_dir = std::move(*common);
    if (!git_dir) {
        return false; // not a git repository: nothing to hide, nothing written
    }
    const fs::path exclude = *git_dir / "info" / "exclude";
    auto text = read_if_exists(exclude);
    if (!text) {
        return std::unexpected(text.error());
    }
    const std::string existing = std::move(*text);
    std::vector<std::string_view> missing;
    for (const std::string_view entry : kLolState) {
        const auto bare = entry.substr(0, entry.size() - 1); // without the trailing slash
        bool covered = false;
        std::istringstream lines(existing);
        for (std::string line; std::getline(lines, line);) {
            auto t = trim(line);
            if (t.starts_with('/')) {
                t.remove_prefix(1);
            }
            covered = covered || t == entry || t == bare;
        }
        if (!covered) {
            missing.push_back(entry);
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
    const auto note = lower(comment);
    return note.contains("setup") || note.contains("bootstrap") || note.contains("install deps");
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

std::optional<std::string> setup_command(std::string_view claude_md) {
    bool in_commands = false;
    bool in_fence = false;
    std::istringstream lines{std::string{claude_md}};
    for (std::string raw; std::getline(lines, raw);) {
        const auto line = trim(raw);
        if (line.starts_with("```")) {
            in_fence = !in_fence;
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
            return std::string{line}; // as written: sh reads its quotes and its comment itself
        }
    }
    return std::nullopt;
}

namespace {

// In the worktree's own git dir (.git/worktrees/<name>/): git never shows it in a status.
constexpr std::string_view kSetupDone = "lol-setup-done";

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
            .fix = std::format("git -C {} switch {}", wt.path.string(), wt.branch)});
    }
    return {};
}

} // namespace

std::expected<Worktree, Error>
ensure_worktree(const fs::path& repo_root, std::string_view name, const RunCommand& run) {
    if (auto ok = check_worktree_name(name); !ok) {
        return std::unexpected(ok.error());
    }
    Worktree wt{.path = repo_root / ".claude" / "worktrees" / std::string{name},
                .branch = std::format("lol/{}", name),
                .created = false,
                .copied_env = {},
                .setup = std::nullopt};
    if (auto ok = exclude_lol_state(repo_root, run); !ok) {
        return std::unexpected(ok.error());
    }
    // Until the checkout is there and whole: a prune must not judge it half made.
    auto held = lock_worktrees(run, repo_root);
    if (!held) {
        return std::unexpected(std::move(held.error()));
    }
    std::optional<WorktreeLock> lock{std::move(*held)};
    if (fs::exists(wt.path)) {
        if (auto ok = check_reusable(repo_root, wt, run); !ok) {
            return std::unexpected(ok.error());
        }
    } else {
        auto branch =
            git(run, repo_root, {"rev-parse", "--verify", "--quiet", "refs/heads/" + wt.branch});
        if (!branch) {
            return std::unexpected(branch.error());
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
    lock.reset(); // setup may take minutes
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
    const fs::path marker = *git_dir / kSetupDone;
    if (fs::exists(marker)) {
        return wt;
    }
    const auto claude_md = wt.path / "CLAUDE.md";
    if (!fs::exists(claude_md)) {
        return wt;
    }
    auto text = read_file(claude_md);
    if (!text) {
        return std::unexpected(text.error());
    }
    wt.setup = setup_command(*text);
    if (!wt.setup) {
        return wt;
    }
    const std::array<std::string, 3> argv{"sh", "-c", *wt.setup};
    auto r = run(argv, wt.path);
    if (!r || r->exit != 0) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format(
                      "worktree setup `{}` failed: {}",
                      *wt.setup,
                      r ? std::string{trim(tail(r->err.empty() ? r->out : r->err))} : r.error()),
                  .fix = std::format("cd {} && {}", wt.path.string(), *wt.setup)});
    }
    if (auto ok = append_lines(marker, {}, {*wt.setup}); !ok) {
        return std::unexpected(ok.error());
    }
    return wt;
}

namespace {

// The commit a fully qualified ref names (a tag of the same short name never stands in for a
// branch); nullopt when there is none.
std::optional<std::string>
commit_of(const RunCommand& run, const fs::path& repo_root, const std::string& ref) {
    auto r = git(run, repo_root, {"rev-parse", "--verify", "--quiet", ref + "^{commit}"});
    if (!r || r->exit != 0) {
        return std::nullopt;
    }
    return std::string{trim(r->out)};
}

// The work at `tip`, the commit `branch_ref` points to, is in the commit `base`: the branch moved
// since it was created (a fresh, untouched worktree is kept), and either every commit of it is an
// ancestor of `base`, or merging it into `base` changes nothing (its changes landed as a squash
// or a rebase).
bool merged_into(const RunCommand& run,
                 const fs::path& repo_root,
                 const std::string& base,
                 const std::string& branch_ref,
                 const std::string& tip) {
    auto reflog = git(run, repo_root, {"reflog", "show", "--format=%H", branch_ref});
    const auto moves = reflog && reflog->exit == 0 ? std::ranges::count(reflog->out, '\n') : 0;
    if (moves <= 1) {
        return false;
    }
    auto ahead = git(run, repo_root, {"rev-list", "--count", base + ".." + tip});
    if (!ahead || ahead->exit != 0) {
        return false;
    }
    if (trim(ahead->out) == "0") {
        return true;
    }
    // Exit 1 is a conflict: not merged. The first output line is the merged tree.
    auto merged = git(run, repo_root, {"merge-tree", "--write-tree", base, tip});
    auto base_tree = git(run, repo_root, {"rev-parse", base + "^{tree}"});
    if (!merged || merged->exit != 0 || !base_tree || base_tree->exit != 0) {
        return false;
    }
    const std::string_view out = merged->out;
    return trim(out.substr(0, out.find('\n'))) == trim(base_tree->out);
}

// Ignored files a tool makes again: lol's own scratch, installed packages, bytecode.
bool is_disposable(const fs::path& rel) {
    return rel.generic_string().starts_with("tmp/lol/") ||
           std::ranges::any_of(
               rel, [](const fs::path& p) { return p == "node_modules" || p == "__pycache__"; });
}

// `rel` in `tree` holds the bytes `rel` in `root` holds, so removing `tree` loses nothing.
bool same_in_root(const fs::path& tree, const fs::path& root, const fs::path& rel) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(tree / rel, ec)) ||
        !fs::is_regular_file(root / rel, ec)) {
        return false;
    }
    const auto mine = read_file(tree / rel);
    const auto theirs = read_file(root / rel);
    return mine && theirs && *mine == *theirs;
}

// Removing the checkout `tree` loses nothing: it is at `tip`, nothing is changed or untracked, and
// every ignored file (git would delete those without a word: an edited .env) is disposable or is
// also in the main checkout. Anything unclear is a no.
bool nothing_to_lose(const RunCommand& run,
                     const fs::path& tree,
                     const fs::path& repo_root,
                     const std::string& tip) {
    if (commit_of(run, tree, "HEAD") != tip) {
        return false;
    }
    auto status = git(
        run, tree, {"status", "--porcelain", "-z", "--untracked-files=all", "--ignored=matching"});
    if (!status || status->exit != 0 || status->truncated) {
        return false;
    }
    std::istringstream entries(status->out);
    for (std::string entry; std::getline(entries, entry, '\0');) {
        if (!entry.starts_with("!! ")) {
            return false;
        }
        const fs::path rel = entry.substr(3);
        if (!is_disposable(rel) && !same_in_root(tree, repo_root, rel)) {
            return false;
        }
    }
    return true;
}

// Where prune puts a checkout before it removes it. No `lol -w` name starts with a dot.
constexpr std::string_view kAside = ".prune-";

std::expected<void, Error> move_checkout(const RunCommand& run,
                                         const fs::path& repo_root,
                                         const fs::path& from,
                                         const fs::path& to) {
    if (fs::exists(to)) { // git would move it inside
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("{} is in the way of {}", to.string(), from.string()),
                  .fix = {}});
    }
    auto moved = git_ok(run, repo_root, {"worktree", "move", from.string(), to.string()});
    if (!moved) {
        return std::unexpected(std::move(moved.error()));
    }
    return {};
}

// Some checkout is on `ref`, or git cannot say.
bool checked_out(const RunCommand& run, const fs::path& repo_root, const std::string& ref) {
    auto list = git_ok(run, repo_root, {"worktree", "list", "--porcelain"});
    return !list || ("\n" + *list).contains("\nbranch " + ref + "\n");
}

} // namespace

std::expected<Pruned, Error> prune_merged_worktrees(const fs::path& repo_root,
                                                    const RunCommand& run) {
    Pruned out;
    // Refresh remote-tracking refs so a merge on the remote is seen. Offline or no remote: the
    // last fetched state of the base branch is what is compared against.
    if (auto remotes = git_ok(run, repo_root, {"remote"}); remotes && !trim(*remotes).empty()) {
        auto fetched = git(run, repo_root, {"fetch", "--prune", "--quiet"});
        if (!fetched || fetched->exit != 0) {
            out.warnings.push_back(
                std::format("git fetch --prune: {}",
                            fetched ? trim(tail(fetched->err)) : fetched.error().message));
        }
    }
    const auto lock = lock_worktrees(run, repo_root);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    auto list = git_ok(run, repo_root, {"worktree", "list", "--porcelain"});
    if (!list) {
        return std::unexpected(list.error());
    }
    // The branch work merges into, as a commit: origin's HEAD, else the first of these that exists.
    std::vector<std::string> candidates{"refs/remotes/origin/main",
                                        "refs/remotes/origin/master",
                                        "refs/heads/main",
                                        "refs/heads/master"};
    if (auto head = git(run, repo_root, {"symbolic-ref", "--quiet", "refs/remotes/origin/HEAD"});
        head && head->exit == 0) {
        candidates.insert(candidates.begin(), std::string{trim(head->out)});
    }
    std::optional<std::string> base;
    for (const auto& candidate : candidates) {
        base = commit_of(run, repo_root, candidate);
        if (base) {
            break;
        }
    }

    const auto prefix = (repo_root / ".claude" / "worktrees").string() + "/";

    struct Entry {
        fs::path path;
        std::string branch;
    };

    std::vector<Entry> entries;
    std::istringstream lines(*list);
    for (std::string line; std::getline(lines, line);) {
        if (line.starts_with("worktree ")) {
            entries.push_back(Entry{.path = line.substr(9), .branch = {}});
        } else if (line.starts_with("branch refs/heads/") && !entries.empty()) {
            entries.back().branch = line.substr(18);
        }
    }

    for (const auto& e : entries) {
        if (!e.path.string().starts_with(prefix) || e.branch.empty()) {
            continue;
        }
        const auto name = e.path.filename().string();
        if (name.starts_with(kAside)) {
            // A prune that died halfway: back to where its owner knows it, judged next time.
            const auto home = e.path.parent_path() / name.substr(kAside.size());
            if (auto back = move_checkout(run, repo_root, e.path, home); !back) {
                out.warnings.push_back(back.error().message);
            }
            continue;
        }
        const auto ref = "refs/heads/" + e.branch;
        const auto tip = commit_of(run, repo_root, ref);
        // A gone upstream alone is no evidence: a branch deleted without a merge may be the only
        // ref left holding its commits. Only the base branch containing the work counts. The
        // checkout is inspected last, right before its removal.
        if (!base || !tip || !merged_into(run, repo_root, *base, ref, *tip) ||
            !nothing_to_lose(run, e.path, repo_root, *tip)) {
            continue;
        }
        // Out of the way first, then looked at again: what is saved under its path from here on
        // is not in the checkout that goes, and what was saved before is seen.
        const auto aside = e.path.parent_path() / (std::string{kAside} + name);
        if (auto moved = move_checkout(run, repo_root, e.path, aside); !moved) {
            out.warnings.push_back(moved.error().message);
            continue;
        }
        if (!nothing_to_lose(run, aside, repo_root, *tip)) {
            if (auto back = move_checkout(run, repo_root, aside, e.path); !back) {
                out.warnings.push_back(back.error().message);
            }
            continue;
        }
        if (auto gone_tree = git_ok(run, repo_root, {"worktree", "remove", aside.string()});
            !gone_tree) {
            out.warnings.push_back(gone_tree.error().message); // git saw something new in it
            if (auto back = move_checkout(run, repo_root, aside, e.path); !back) {
                out.warnings.push_back(back.error().message);
            }
            continue;
        }
        out.removed.push_back(e.path);
        if (e.branch.starts_with("lol/") && !checked_out(run, repo_root, ref)) {
            // Only the commit verified above: a commit made meanwhile keeps its branch.
            auto deleted = git(run, repo_root, {"update-ref", "-d", ref, *tip});
            if (!deleted || deleted->exit != 0) {
                out.warnings.push_back(
                    std::format("git update-ref -d {}: {}",
                                ref,
                                deleted ? trim(tail(deleted->err)) : deleted.error().message));
                continue;
            }
            // Its upstream setting goes too, as with `git branch -D`. Non-zero: it had none.
            if (auto section =
                    git(run, repo_root, {"config", "--remove-section", "branch." + e.branch});
                !section) {
                out.warnings.push_back(section.error().message);
            }
        }
    }
    if (auto pruned = git(run, repo_root, {"worktree", "prune"}); !pruned || pruned->exit != 0) {
        out.warnings.push_back(std::format(
            "git worktree prune: {}", pruned ? trim(tail(pruned->err)) : pruned.error().message));
    }
    return out;
}

} // namespace lol::app
