#include "lol/app/worktree_trash.hpp"

#include "lol/app/git_blob.hpp"
#include "lol/app/worktree_evidence.hpp"
#include "lol/app/worktree_git.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <climits>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <format>
#include <fstream>
#include <map>
#include <ranges>
#include <span>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace lol::app::worktrees {

namespace fs = std::filesystem;

namespace {

constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr std::chrono::hours kStaysWhole{24};
constexpr std::size_t kNamed = 5; // of the files that stay, in the log's line
constexpr std::string_view kCutShort = "cut short as lol ended: the next pass goes on";

// What git keeps of a worktree at rest (.git/worktrees/<name>/), and lol's marks that it was made
// ready. Any other name there is something only that record holds: a merge, a rebase or a bisect
// that is open, a lock, submodules, settings of its own.
constexpr std::array<std::string_view, 12> kRecordAtRest{"COMMIT_EDITMSG",
                                                         "FETCH_HEAD",
                                                         "HEAD",
                                                         "MERGE_RR",
                                                         "ORIG_HEAD",
                                                         "REBASE_HEAD",
                                                         "commondir",
                                                         "gitdir",
                                                         "index",
                                                         "logs",
                                                         "lol-setup-done",
                                                         "lol-submodules-done"};

// Are the bytes of `name` in the directory `dir` the git object `oid`? A link's are its target.
bool holds_blob(int dir, const std::string& name, const struct stat& st, std::string_view oid) {
    BlobHash hash(oid.size(), static_cast<std::uint64_t>(st.st_size));
    std::array<char, 64UZ * 1024> buf{};
    static_assert(sizeof buf > PATH_MAX);
    if (S_ISLNK(st.st_mode)) {
        const auto n = ::readlinkat(dir, name.c_str(), buf.data(), buf.size());
        hash.feed({buf.data(), n > 0 ? static_cast<std::size_t>(n) : 0});
        return hash.hex() == oid;
    }
    const tools::UniqueFd file(
        ::openat(dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!file) {
        return false;
    }
    for (;;) {
        const auto n = ::read(file.get(), buf.data(), buf.size());
        if (n == 0) {
            return hash.hex() == oid;
        }
        if (n > 0) {
            hash.feed({buf.data(), static_cast<std::size_t>(n)});
        } else if (errno != EINTR) {
            return false;
        }
    }
}

// Has nobody written, or replaced, the file between the two looks?
bool same_file(const struct stat& a, const struct stat& b) {
    const auto key = [](const struct stat& s) {
        return std::tuple{s.st_dev,
                          s.st_ino,
                          s.st_size,
                          s.st_mtim.tv_sec,
                          s.st_mtim.tv_nsec,
                          s.st_ctim.tv_sec,
                          s.st_ctim.tv_nsec};
    };
    return key(a) == key(b);
}

} // namespace

bool Unlinker::open_parent(const fs::path& rel) {
    const auto parent = rel.parent_path();
    if (dir_ && parent == parent_) {
        return true;
    }
    dir_ = open_below(top_, parent);
    parent_ = parent;
    if (!dir_ && (errno == EACCES || errno == EPERM)) {
        refuse(rel);
    }
    return static_cast<bool>(dir_);
}

std::optional<Unlinker::Found> Unlinker::find(const fs::path& rel) {
    if (!open_parent(rel)) {
        return std::nullopt;
    }
    Found found{.name = rel.filename().string()};
    if (::fstatat(dir_.get(), found.name.c_str(), &found.st, AT_SYMLINK_NOFOLLOW) != 0 ||
        !(S_ISREG(found.st.st_mode) || S_ISLNK(found.st.st_mode))) {
        return std::nullopt;
    }
    return found;
}

void Unlinker::unlink(const fs::path& rel, const std::string& name, int flags) {
    if (::unlinkat(dir_.get(), name.c_str(), flags) == 0) {
        dropped_ += flags == 0 ? 1 : 0;
    } else if (errno != ENOENT && errno != ENOTEMPTY && errno != EEXIST) {
        refuse(rel);
    }
}

void Unlinker::refuse(const fs::path& rel) {
    if (++refused_ == 1) {
        first_refused_ = std::format(
            "{} cannot be removed ({})", rel.string(), std::generic_category().message(errno));
    }
}

std::string Unlinker::refused() const {
    return refused_ < 2 ? first_refused_
                        : std::format("{}, nor can {} more", first_refused_, refused_ - 1);
}

void Unlinker::drop_seen(const fs::path& rel, const struct stat& seen) {
    // Not the ctime: it moves when another name of the same file goes.
    const auto key = [](const struct stat& s) {
        return std::tuple{s.st_dev, s.st_ino, s.st_size, s.st_mtim.tv_sec, s.st_mtim.tv_nsec};
    };
    if (const auto file = find(rel); file && key(file->st) == key(seen)) {
        unlink(rel, file->name, 0);
    }
}

void Unlinker::drop_blob(const fs::path& rel, std::string_view oid) {
    const auto file = find(rel);
    if (!file || !holds_blob(dir_.get(), file->name, file->st, oid)) {
        return;
    }
    if (const auto now = find(rel); now && same_file(file->st, now->st)) {
        unlink(rel, file->name, 0);
    }
}

void Unlinker::drop_dir(const fs::path& rel) {
    if (open_parent(rel)) {
        unlink(rel, rel.filename().string(), AT_REMOVEDIR);
    }
}

namespace {

// When lol moved the worktree at `path` to the trash, in seconds since the epoch: the `<secs>-`
// lol gave its name with the move. nullopt = not lol's: a number from before there was a lol is
// somebody's own name (`2024-notes`).
std::optional<std::int64_t> moved_at(const fs::path& path) {
    using namespace std::chrono;
    const auto name = path.filename().string();
    const auto digits = name.substr(0, name.find('-'));
    std::int64_t secs = 0;
    const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), secs);
    const bool whole = ec == std::errc{} && end == digits.data() + digits.size();
    const auto first = sys_seconds{sys_days{2026y / January / 1}}.time_since_epoch().count();
    return whole && digits.size() < name.size() && secs >= first ? std::optional{secs}
                                                                 : std::nullopt;
}

// What git's own record of the worktree at `path` holds that nothing else does; nullopt = nothing.
std::optional<std::string> only_in_record(const fs::path& path, const RunCommand& run) {
    const auto record = rev_parse_path(run, path, "--git-dir");
    if (!record || !*record) {
        return "git cannot say where its record of it is";
    }
    std::error_code ec;
    for (fs::directory_iterator it(**record, ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        // Refs of its own (refs/worktree, refs/bisect): none = empty directories.
        bool at_rest = std::ranges::contains(kRecordAtRest, name);
        if (name == "refs") {
            at_rest = true;
            each_file(**record, name, [&at_rest](const fs::path&) {
                at_rest = false;
                return false;
            });
        }
        if (!at_rest) {
            return std::format("git's record of it holds `{}`", name);
        }
    }
    if (ec) {
        return std::format("git's record of it cannot be read: {}", ec.message());
    }
    const auto staged = git(run, path, {"diff-index", "--cached", "--quiet", "HEAD"});
    if (!staged || staged->exit > 1 || staged->exit < 0) {
        return "git cannot say what is staged in it";
    }
    return staged->exit == 1 ? std::optional<std::string>{"edits are staged in it"} : std::nullopt;
}

// The commit of the worktree at `path`, when a branch holds it and nobody is at work there. Else
// why nothing of it may be touched.
std::expected<std::string, std::string>
at_rest(const fs::path& path, const PruneOptions& options, const RunCommand& run) {
    if (options.in_use && options.in_use(path)) {
        return std::unexpected("a live session holds it");
    }
    // Without its `.git` file git takes the main checkout around the trash for it.
    std::error_code ec;
    const auto top = rev_parse_path(run, path, "--show-toplevel");
    if (!top || !*top || !fs::equivalent(**top, path, ec)) {
        return std::unexpected("git does not know it as a worktree");
    }
    if (auto held = only_in_record(path, run)) {
        return std::unexpected(std::move(*held));
    }
    const auto branch = git_ok(run, path, {"branch", "--show-current"});
    const auto head = git_ok(run, path, {"rev-parse", "HEAD"});
    if (!branch || !head) {
        return std::unexpected(!branch ? branch.error().message : head.error().message);
    }
    if (trim(*branch).empty()) {
        return std::unexpected("a detached HEAD: its commits may be on no branch");
    }
    const std::string on{trim(*branch)};
    auto commit = std::string{trim(*head)};
    const auto kept = git_ok(run, path, {"rev-parse", "--verify", "refs/heads/" + on});
    if (!kept || trim(*kept) != commit) {
        return std::unexpected(std::format("the branch {} does not hold its commit", on));
    }
    auto stray = stray_commit(path, on, run);
    if (!stray) {
        return std::unexpected(stray.error().message);
    }
    if (auto why = std::move(*stray)) {
        return std::unexpected(std::move(*why));
    }
    if (auto why = in_use_now(path, commit, run)) {
        return std::unexpected(std::move(*why));
    }
    return commit;
}

// `files`, the first few by name.
std::string named(std::vector<std::string> files) {
    std::ranges::sort(files);
    auto out = std::format("{} left in it: ", files.size());
    for (const auto& file : files | std::views::take(kNamed)) {
        out += (&file == files.data() ? "" : ", ") + file;
    }
    if (files.size() > kNamed) {
        out += std::format(" and {} more", files.size() - kNamed);
    }
    return out;
}

// A file that may go.
struct Going {
    fs::path file;
    struct stat seen{};
    int late = 0;         // Evidence::proves
    std::size_t turn = 0; // among those as late
};

// The file or link at `path`, when it is as it was before the move at `moved`: neither written nor
// put there since (`mv` and `cp -p` keep the time it was written). One with other names only not
// written: a link made or gone elsewhere moves its ctime too, and what it holds is there as well.
std::optional<struct stat> as_moved(const fs::path& path, std::int64_t moved) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || st.st_mtim.tv_sec >= moved ||
        (st.st_nlink == 1 && st.st_ctim.tv_sec >= moved)) {
        return std::nullopt;
    }
    return st;
}

// Takes the worktree's emptied directory away, only while there is nothing but `.git` in it.
bool drop_top(const fs::path& path) {
    const auto link = read_file(path / ".git");
    if (!link || ::unlink((path / ".git").c_str()) != 0) {
        return false;
    }
    // Gone already: another lol took the empty one away in between, and leaves the telling to us.
    if (::rmdir(path.c_str()) == 0 || errno == ENOENT) {
        return true;
    }
    std::ofstream(path / ".git") << *link; // something came into it: a worktree as before
    return false;
}

} // namespace

std::expected<std::string, std::string> empty_trashed(const fs::path& root,
                                                      const fs::path& path,
                                                      const PruneOptions& options,
                                                      const RunCommand& run) {
    const auto moved = moved_at(path);
    if (!moved) {
        return std::unexpected("lol did not move it to the trash");
    }
    const std::chrono::sys_seconds since{std::chrono::seconds{*moved}};
    if (options.now < since + kStaysWhole) {
        return std::unexpected("it came to the trash less than a day ago");
    }
    // An empty one (lol was killed as it took it away) or none: git drops its record in time.
    std::error_code ec;
    if (::rmdir(path.c_str()) == 0 || !fs::exists(fs::symlink_status(path, ec))) {
        return std::unexpected("its directory is gone, git still has a record of it "
                               "(`git worktree prune` drops it, `git gc` in time)");
    }
    const tools::UniqueFd trash(::open(path.parent_path().c_str(), kDirFlags));
    const auto top = lock_unless_live(open_below(trash.get(), path.filename()));
    if (!top) {
        return std::unexpected("another lol is at work in it");
    }
    if (!*top) {
        return std::unexpected("its directory cannot be opened");
    }
    // A stop ends git's answers too: none of them says anything about the worktree then.
    const auto stays = [&options](const std::string& why) {
        return std::unexpected(options.stop.stop_requested() ? std::string{kCutShort} : why);
    };
    const auto commit = at_rest(path, options, run);
    if (!commit) {
        return stays(commit.error());
    }
    auto committed = files_of(path, *commit, run);
    if (!committed) {
        return stays(committed.error());
    }

    Evidence evidence{path, root, std::move(*committed), options, run};
    Unlinker unlinker{top->get()};
    // Every rule is asked before the first file goes: a file with two names in here (esbuild's
    // binary, in two packages) looks changed once one of them is gone.
    std::vector<std::pair<fs::path, std::string_view>> held_by_git;
    std::vector<Going> going;
    std::map<std::pair<dev_t, ino_t>, std::size_t> linked;
    const auto dirs = each_file(path, {}, [&](const fs::path& file) {
        const auto git_has = evidence.committed().find(file.generic_string());
        if (git_has != evidence.committed().end()) {
            held_by_git.emplace_back(file, git_has->second);
        } else if (const auto seen = as_moved(path / file, *moved); seen && evidence.again(file)) {
            // The names of one file go one after the other: cut short between them, the last one
            // would look changed for good.
            const auto turn =
                seen->st_nlink > 1
                    ? linked.try_emplace({seen->st_dev, seen->st_ino}, going.size()).first->second
                    : going.size();
            going.push_back(
                {.file = file, .seen = *seen, .late = Evidence::proves(file), .turn = turn});
        }
        return !options.stop.stop_requested();
    });
    for (const auto& [file, oid] : held_by_git) {
        if (options.stop.stop_requested()) {
            break;
        }
        unlinker.drop_blob(file, oid);
    }
    // What proves others goes last, and only when those are gone: what is left of a build when this
    // is cut short, or refused, is still known for what it is.
    std::ranges::sort(going, {}, [](const Going& g) { return std::pair{g.late, g.turn}; });
    for (const auto& g : going) {
        if (options.stop.stop_requested() || (g.late > 0 && !unlinker.refused().empty())) {
            break;
        }
        // The main checkout's `.env` may be another one by now.
        if (!g.file.native().starts_with(".env") || evidence.again(g.file)) {
            unlinker.drop_seen(g.file, g.seen);
        }
    }
    if (options.stop.stop_requested()) {
        return std::unexpected(std::string{kCutShort});
    }
    for (const auto& dir : dirs | std::views::reverse) {
        if (!dir.empty()) {
            unlinker.drop_dir(dir);
        }
    }

    // What stays is read off the disk, not reckoned.
    std::vector<std::string> left;
    const auto still = each_file(path, {}, [&](const fs::path& file) {
        left.push_back(file.empty() ? "." : file.generic_string());
        return true;
    });
    const auto refused = unlinker.refused();
    if (!left.empty() || still.size() > 1) {
        return std::unexpected(std::format("{}{}{}",
                                           left.empty() ? "" : named(std::move(left)),
                                           refused.empty() ? "" : "; ",
                                           refused));
    }
    if (!drop_top(path)) {
        return std::unexpected("its directory cannot be removed");
    }
    std::string done = std::format("{} files, none an only copy", unlinker.dropped());
    if (auto dropped = git_ok(run, root, {"worktree", "remove", path.string()}); !dropped) {
        done += std::format("; git kept its record of it: {}", dropped.error().message);
    }
    return done;
}

} // namespace lol::app::worktrees
