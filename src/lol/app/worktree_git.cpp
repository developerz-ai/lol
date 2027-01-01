#include "lol/app/worktree_git.hpp"

#include "lol/app/log.hpp"
#include "lol/config/scrub.hpp"
#include "lol/os/process.hpp"
#include "lol/tools/process.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <set>
#include <span>
#include <system_error>
#include <utility>

namespace lol::app::worktrees {

namespace fs = std::filesystem;

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

std::string tail(std::string_view text, std::size_t max) {
    return std::string{config::last_marked(text, max)};
}

std::expected<CommandResult, Error>
git(const RunCommand& run, const fs::path& dir, const std::vector<std::string>& args) {
    std::vector<std::string> argv{"git", "-C", dir.string()};
    argv.insert(argv.end(), args.begin(), args.end());
    auto r = run(argv, dir);
    if (!r) { // it is not there, did not end in time, or lol was stopped
        const bool there = !tools::find_program("git").empty();
        return std::unexpected(Error{.exit = Exit::stopped,
                                     .message = there ? r.error() : "cannot run git: " + r.error(),
                                     .fix = there ? "" : "install git and put it on PATH"});
    }
    return std::move(*r);
}

std::expected<CommandResult, Error>
git(const RunCommand& run, const fs::path& dir, std::initializer_list<std::string_view> args) {
    return git(run, dir, std::vector<std::string>(args.begin(), args.end()));
}

std::expected<std::string, Error>
git_ok(const RunCommand& run, const fs::path& dir, std::initializer_list<std::string_view> args) {
    return git_ok(run, dir, std::vector<std::string>(args.begin(), args.end()));
}

std::expected<std::string, Error>
git_ok(const RunCommand& run, const fs::path& dir, const std::vector<std::string>& args) {
    auto r = git(run, dir, args);
    if (!r) {
        return std::unexpected(r.error());
    }
    if (r->exit != 0) {
        std::string cmd = "git";
        for (const auto& a : args) {
            cmd += ' ';
            cmd += a;
        }
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("{} failed: {}", cmd, trim(tail(r->err.shown()))),
                  .fix = {}});
    }
    if (r->truncated) { // half an answer is a wrong one: a changed file would look unchanged
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("git {} says more than lol reads", args.front()),
                  .fix = {}});
    }
    return std::move(r->out);
}

std::expected<std::optional<fs::path>, Error>
rev_parse_path(const RunCommand& run, const fs::path& dir, std::string_view what) {
    auto r = git(run, dir, {"rev-parse", "--path-format=absolute", what});
    if (!r) {
        return std::unexpected(r.error());
    }
    if (r->exit != 0) {
        return std::nullopt;
    }
    return fs::path{r->out.substr(0, r->out.rfind('\n'))}; // the path may end in a blank
}

std::expected<bool, Error>
is_ancestor(const RunCommand& run, const fs::path& dir, std::string_view a, std::string_view b) {
    auto r = git(run, dir, {"merge-base", "--is-ancestor", a, b});
    if (!r) {
        return std::unexpected(r.error());
    }
    return r->exit == 0;
}

namespace {

// The patch of a commit as git writes it, less where in its files it stands: its hash, taken in a
// pipe, since a lockfile alone may be more than lol reads of a command. Where a step fails, the
// commit's own id goes into it, so that no other has the same.
std::expected<std::string, Error>
patch_of(const RunCommand& run, const fs::path& dir, std::string_view commit) {
    const std::array<std::string, 5> argv{
        "sh",
        "-c",
        "{ git diff-tree -p --root --no-commit-id --no-ext-diff --no-textconv \"$1\" || "
        "echo \"$1\"; } | "
        "{ LC_ALL=C sed -e 's/^@@ .*/@@/' -e '/^index /d' || echo \"$1\"; } | "
        "git hash-object --stdin",
        "sh",
        std::string{commit}};
    auto r = run(argv, dir);
    if (!r || r->exit != 0) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("cannot read the patch of {}: {}",
                                         commit,
                                         r ? trim(tail(r->err.shown())) : r.error()),
                  .fix = {}});
    }
    return std::move(r->out);
}

// Is each commit of `tip` that `base` lacks there as the same patch? Git's marks only find the
// ones to compare: it takes patches for the same that differ in blanks or in a file's last newline
// (a Python line out of its loop). A merge commit it never marks, whatever was resolved in it.
std::expected<bool, Error> same_patches(const RunCommand& run,
                                        const fs::path& dir,
                                        const std::string& base,
                                        const std::string& tip) {
    const auto range = std::format("{}...{}", base, tip);
    const auto ours = git_ok(run, dir, {"rev-list", "--right-only", "--cherry-mark", range});
    if (!ours) {
        return std::unexpected(ours.error());
    }
    if (!ours->starts_with('=') || ours->contains("\n+")) {
        return false;
    }
    const auto theirs = git_ok(run, dir, {"rev-list", "--left-only", "--cherry-mark", range});
    if (!theirs) {
        return std::unexpected(theirs.error());
    }
    std::set<std::string> there;
    for (const auto part : std::views::split(*theirs, '\n')) {
        const std::string_view line{part};
        if (!line.starts_with('=')) {
            continue;
        }
        auto patch = patch_of(run, dir, line.substr(1));
        if (!patch) {
            return std::unexpected(patch.error());
        }
        there.insert(std::move(*patch));
    }
    for (const auto part : std::views::split(trim(*ours), '\n')) {
        const auto patch = patch_of(run, dir, std::string_view{part}.substr(1));
        if (!patch) {
            return std::unexpected(patch.error());
        }
        if (!there.contains(*patch)) {
            return false;
        }
    }
    return true;
}

} // namespace

std::expected<bool, Error> landed(const RunCommand& run,
                                  const fs::path& dir,
                                  const std::string& commit,
                                  const std::string& base) {
    if (auto in_history = is_ancestor(run, dir, commit, base); !in_history || *in_history) {
        return in_history;
    }
    if (auto each = same_patches(run, dir, base, commit); !each || *each) {
        return each;
    }
    const auto fork = git(run, dir, {"merge-base", base, commit});
    if (!fork) {
        return std::unexpected(fork.error());
    }
    if (fork->exit != 0) {
        return false; // nothing in common
    }
    // All of it as one commit, which no ref holds.
    auto whole = git_ok(run,
                        dir,
                        {"-c",
                         "user.name=lol",
                         "-c",
                         "user.email=lol@localhost",
                         "commit-tree",
                         commit + "^{tree}",
                         "-p",
                         trim(fork->out),
                         "-m",
                         "as one"});
    if (!whole) {
        return std::unexpected(whole.error());
    }
    return same_patches(run, dir, base, std::string{trim(*whole)});
}

tools::UniqueFd open_file(const fs::path& path) {
    tools::UniqueFd fd(::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    struct stat st{};
    return fd && ::fstat(fd.get(), &st) == 0 && S_ISREG(st.st_mode) ? std::move(fd)
                                                                    : tools::UniqueFd{};
}

std::expected<std::string, Error> read_file(const fs::path& path) {
    std::string text;
    std::array<char, 16UZ * 1024> piece{};
    for (const auto fd = open_file(path); fd;) {
        const auto n = ::read(fd.get(), piece.data(), piece.size());
        if (n == 0) {
            return text;
        }
        if (n > 0) {
            text.append(piece.data(), static_cast<std::size_t>(n));
        } else if (errno != EINTR) {
            break;
        }
    }
    return std::unexpected(Error{
        .exit = Exit::stopped, .message = std::format("cannot read {}", path.string()), .fix = {}});
}

std::expected<std::string, Error> read_if_exists(const fs::path& path) {
    if (!fs::exists(path)) {
        return std::string{};
    }
    return read_file(path);
}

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

fs::path main_checkout(const fs::path& dir, const RunCommand& run) {
    // A path git names for `dir`, or nothing when git cannot say.
    const auto path_of = [&run](const fs::path& at,
                                std::string_view what) -> std::optional<fs::path> {
        auto found = rev_parse_path(run, at, what);
        return found ? std::move(*found) : std::nullopt;
    };
    const auto git_dir = path_of(dir, "--git-common-dir");
    const auto top = path_of(dir, "--show-toplevel");
    if (!git_dir || !top) {
        return dir;
    }
    if (path_of(dir, "--git-dir") == git_dir) {
        return *top; // no linked worktree
    }
    std::error_code ec;
    auto checkout = git_dir->filename() == ".git" ? git_dir->parent_path() : dir;
    // To the outermost: a worktree can hold another one.
    for (auto at = *top; at.has_relative_path(); at = at.parent_path()) {
        if (at.filename() != "worktrees" || at.parent_path().filename() != ".claude") {
            continue;
        }
        const auto candidate = at.parent_path().parent_path();
        if (const auto theirs = path_of(candidate, "--git-common-dir");
            theirs && fs::equivalent(*theirs, *git_dir, ec)) {
            checkout = candidate;
        }
    }
    return checkout;
}

std::expected<std::vector<Listed>, Error> list_worktrees(const fs::path& dir,
                                                         const RunCommand& run) {
    // -z: a line break in a path ends no line.
    auto out = git_ok(run, dir, {"worktree", "list", "--porcelain", "-z"});
    if (!out) {
        return std::unexpected(out.error());
    }
    std::vector<Listed> listed;
    for (const auto part : std::views::split(std::string_view{*out}, '\0')) {
        const std::string_view line{part};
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

std::optional<std::string> merge_head(const fs::path& tree, const RunCommand& run) {
    const auto r = git(run, tree, {"rev-parse", "--verify", "--quiet", "MERGE_HEAD"});
    return r && r->exit == 0 ? std::optional{std::string{trim(r->out)}} : std::nullopt;
}

std::optional<std::string>
base_ref(const fs::path& root, const std::string& named, const RunCommand& run) {
    if (!named.empty()) {
        return named;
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

Begun work_begun(const fs::path& tree, const std::string& branch, const RunCommand& run) {
    const auto log = git(run, tree, {"rev-list", "-g", "refs/heads/" + branch, "--"});
    const auto entries = log && log->exit == 0 ? std::ranges::count(log->out, '\n') : 0;
    return entries == 0 ? Begun::unknown : entries == 1 ? Begun::no : Begun::yes;
}

std::expected<std::optional<std::string>, Error>
stray_commit(const fs::path& tree, const std::string& branch, const RunCommand& run) {
    // Only `log` has the reason of an entry, and it may print signatures between them.
    auto head = git_ok(run, tree, {"log", "-g", "--no-show-signature", "--format=%H %gs", "HEAD"});
    auto own = git_ok(run, tree, {"rev-list", "-g", "refs/heads/" + branch, "--"});
    if (!head || !own) {
        return std::unexpected(!head ? head.error() : own.error());
    }
    std::set<std::string, std::less<>> known;
    for (const auto line : std::views::split(std::string_view{*own}, '\n')) {
        known.emplace(std::string_view{line});
    }
    std::set<std::string, std::less<>> unknown;
    for (const auto part : std::views::split(std::string_view{*head}, '\n')) {
        const std::string_view line{part};
        const auto sha = line.substr(0, line.find(' '));
        if (!sha.empty() && !line.substr(sha.size()).starts_with(" rebase") &&
            !known.contains(sha)) {
            unknown.emplace(sha);
        }
    }
    if (unknown.empty()) {
        return std::optional<std::string>{};
    }
    std::vector<std::string> args{"rev-list", "--max-count=1", "--ignore-missing"};
    args.insert(args.end(), unknown.begin(), unknown.end());
    args.insert(args.end(), {"--not", "--all"});
    std::ranges::copy_if(known, std::back_inserter(args), [](const auto& k) { return !k.empty(); });
    auto stray = git(run, tree, args);
    if (!stray) {
        return std::unexpected(stray.error());
    }
    const auto sha = trim(stray->out);
    if (stray->exit != 0) {
        return std::optional<std::string>{
            std::format("its commits on no branch cannot be listed: {}", trim(stray->err.shown()))};
    }
    return sha.empty() ? std::optional<std::string>{}
                       : std::optional<std::string>{std::format(
                             "commit {} is on no branch: only this worktree's history has it",
                             sha.substr(0, 12))};
}

void free_name(const fs::path& root,
               const fs::path& path,
               const std::string& branch,
               const RunCommand& run) {
    const auto trashed = path.filename().string(); // <secs>-<name>
    if (branch != "lol/" + trashed.substr(trashed.find('-') + 1)) {
        return;
    }
    if (auto renamed = git_ok(run, root, {"branch", "-m", branch, "lol/trash/" + trashed});
        !renamed) {
        log::warn("worktrees: {}", renamed.error().message);
    }
}

std::optional<tools::UniqueFd> lock_unless_live(tools::UniqueFd dir) {
    if (!dir) {
        return dir;
    }
    int locked = ::flock(dir.get(), LOCK_EX | LOCK_NB);
    while (locked != 0 && errno == EINTR) {
        locked = ::flock(dir.get(), LOCK_EX | LOCK_NB);
    }
    if (locked != 0 && errno == EWOULDBLOCK) {
        return std::nullopt;
    }
    return dir;
}

bool process_inside(const fs::path& dir) {
    std::error_code ec;
    const auto real = fs::weakly_canonical(dir, ec);
    return !ec && std::ranges::any_of(os::process_places(), [&](const fs::path& place) {
        const auto rel = place.lexically_relative(real);
        return !rel.empty() && *rel.begin() != ".."; // `..cache` is a name inside it
    });
}

std::optional<std::string>
in_use_now(const fs::path& tree, const std::string& head, const RunCommand& run) {
    if (merge_head(tree, run)) {
        return "a merge is open in it";
    }
    if (const auto now = git_ok(run, tree, {"rev-parse", "HEAD"}); !now || trim(*now) != head) {
        return "a commit was made in it just now";
    }
    if (process_inside(tree)) {
        return "a process is running inside it";
    }
    return std::nullopt;
}

} // namespace lol::app::worktrees
