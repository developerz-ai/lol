#include "lol/app/worktree_remove.hpp"

#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <format>
#include <optional>
#include <ranges>
#include <string_view>
#include <system_error>
#include <vector>

namespace lol::app::worktrees {

namespace fs = std::filesystem;

namespace {

std::string why_not(int error) {
    return std::generic_category().message(error);
}

bool before(const timespec& a, const timespec& b) {
    return a.tv_sec != b.tv_sec ? a.tv_sec < b.tv_sec : a.tv_nsec < b.tv_nsec;
}

// What is in the tree, each path relative to it. Every directory comes before what it holds.
struct Contents {
    std::vector<std::string> files; // all that is no directory: a link is not followed
    std::vector<std::string> dirs;
};

std::expected<Contents, std::string> contents_of(const fs::path& tree) {
    Contents out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(tree, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) {
            break;
        }
        auto rel = it->path().lexically_relative(tree).generic_string();
        if (rel == ".git") {
            it.disable_recursion_pending();
        } else {
            (fs::is_directory(status) ? out.dirs : out.files).push_back(std::move(rel));
        }
    }
    if (ec) {
        return std::unexpected(std::format("{} cannot be read: {}", tree.string(), ec.message()));
    }
    return out;
}

// A read lease on a file nobody can write to: held until destroyed.
class Unwritten {
public:
    // Why there is none: someone can write to it, or the filesystem cannot tell.
    static std::expected<Unwritten, std::string> take(const fs::path& file,
                                                      const std::string& rel) {
        tools::UniqueFd fd(
            ::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC));
        if (fd.get() < 0) {
            return std::unexpected(std::format("{} cannot be opened: {}", rel, why_not(errno)));
        }
        // Told that someone wants to write by a signal that is ignored: SIGIO would end lol.
        if (::fcntl(fd.get(), F_SETSIG, SIGURG) != 0 ||
            ::fcntl(fd.get(), F_SETLEASE, F_RDLCK) != 0) {
            const int error = errno;
            return std::unexpected(
                error == EAGAIN
                    ? std::format("a process has {} open for writing", rel)
                    : std::format("nothing here can tell whether a process writes to {}: {}",
                                  rel,
                                  why_not(error)));
        }
        return Unwritten(std::move(fd));
    }

    [[nodiscard]] int fd() const { return fd_.get(); }

    // Nobody waits to open it for writing either.
    [[nodiscard]] bool still() const { return ::fcntl(fd_.get(), F_GETLEASE) == F_RDLCK; }

private:
    explicit Unwritten(tools::UniqueFd fd) : fd_(std::move(fd)) {}

    tools::UniqueFd fd_;
};

// Why the file `rel` must stay, else nothing; deleted when `now`.
std::optional<std::string> let_go(const Removal& r, const std::string& rel, bool now) {
    const auto file = r.tree / rel;
    struct stat at{};
    if (::lstat(file.c_str(), &at) != 0) {
        return std::format("{} cannot be looked at: {}", rel, why_not(errno));
    }
    // Links, pipes and sockets hold no bytes anyone could be writing.
    std::optional<Unwritten> lease;
    if (S_ISREG(at.st_mode)) {
        auto taken = Unwritten::take(file, rel);
        if (!taken) {
            return std::move(taken.error());
        }
        lease.emplace(std::move(*taken));
        if (::fstat(lease->fd(), &at) != 0) {
            return std::format("{} cannot be looked at: {}", rel, why_not(errno));
        }
    }
    if (r.held_by_git.contains(rel) && !before(at.st_ctim, r.checked)) {
        return std::format("{} changed while it was being removed", rel);
    }
    if (!now) {
        return std::nullopt;
    }
    if (lease && !lease->still()) {
        return std::format("a process is opening {} for writing", rel);
    }
    if (::unlink(file.c_str()) != 0) {
        return std::format("{} cannot be removed: {}", rel, why_not(errno));
    }
    return std::nullopt;
}

} // namespace

timespec file_clock() {
    timespec now{};
    (void)::clock_gettime(CLOCK_REALTIME_COARSE, &now); // fails only for a bad clock id
    return now;
}

std::expected<void, NotRemoved> remove_files(const Removal& removal) {
    const auto contents = contents_of(removal.tree);
    if (!contents) {
        return std::unexpected(NotRemoved{.why = contents.error()});
    }
    // All of it is looked at before any of it goes.
    for (const auto& rel : contents->files) {
        if (!removal.held_by_git.contains(rel) && !removal.made_again(rel)) {
            return std::unexpected(NotRemoved{.why = std::format("{} would be lost", rel)});
        }
        if (auto why = let_go(removal, rel, false)) {
            return std::unexpected(NotRemoved{.why = std::move(*why)});
        }
    }
    for (const auto& rel : contents->dirs) {
        if (::access((removal.tree / rel).c_str(), W_OK | X_OK) != 0) {
            return std::unexpected(
                NotRemoved{.why = std::format("{} cannot be written to: {}", rel, why_not(errno))});
        }
    }
    for (const auto& rel : contents->files) {
        if (auto why = let_go(removal, rel, true)) {
            return std::unexpected(NotRemoved{.why = std::move(*why), .begun = true});
        }
    }
    for (const auto& rel : contents->dirs | std::views::reverse) { // what a directory holds, first
        if (::rmdir((removal.tree / rel).c_str()) != 0) {
            return std::unexpected(NotRemoved{
                .why = errno == ENOTEMPTY || errno == EEXIST
                           ? std::format("something appeared in {} while it was being removed", rel)
                           : std::format("{} cannot be removed: {}", rel, why_not(errno)),
                .begun = true});
        }
    }
    return {};
}

} // namespace lol::app::worktrees
