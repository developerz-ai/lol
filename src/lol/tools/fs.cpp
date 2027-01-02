#include "lol/tools/fs.hpp"

#include "lol/os/file.hpp"
#include "lol/simd/simd.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/lru.hpp"
#include "lol/tools/state.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools {

namespace {

std::string sys_error(const std::filesystem::path& p, std::string_view what) {
    return std::format(
        "{}: {} failed: {}", p.string(), what, std::generic_category().message(errno));
}

std::expected<void, std::string>
write_all(int fd, std::string_view content, const std::filesystem::path& p) {
    while (!content.empty()) {
        const auto n = ::write(fd, content.data(), content.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(sys_error(p, "write"));
        }
        content.remove_prefix(static_cast<std::size_t>(n));
    }
    return {};
}

// A file from an open fd with bounded read(2) calls, stopping once it holds more than `max_bytes`
// (nullopt): the limit holds for a file that grows after its size was checked. A file truncated
// while it is read ends the copy early instead of faulting (an mmap of it would SIGBUS).
std::expected<std::optional<std::string>, std::string>
read_fd(int fd, const std::filesystem::path& p, std::size_t max_bytes) {
    std::string out;
    std::array<char, 64UZ * 1024> buf{};
    for (;;) {
        const auto n = ::read(fd, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(sys_error(p, "read"));
        }
        if (n == 0) {
            return out;
        }
        if (static_cast<std::size_t>(n) > max_bytes - out.size()) {
            return std::nullopt;
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
}

// Makes a rename into `dir` durable: the new directory entry survives a crash only once the
// directory itself is synced. A directory the user may write but not read (mode 0300) cannot be
// opened to fsync: the file just renamed into it (`inside`) is opened instead, for reading or else
// for writing (a write-only file; never truncated), and its whole file system synced; a file
// neither way open (mode 0000) leaves sync(2). A file system that takes no fsync of a directory
// (EINVAL) keeps no state to flush. None of these turns a write that landed into an error.
std::expected<void, std::string> sync_dir(const std::filesystem::path& dir,
                                          const std::filesystem::path& inside,
                                          const SyncFs& sync_fs = sync_file_system) {
    const UniqueFd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!fd) {
        if (errno != EACCES && errno != EPERM) {
            return std::unexpected(sys_error(dir, "open"));
        }
        int raw = ::open(inside.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (raw < 0 && (errno == EACCES || errno == EPERM)) {
            raw = ::open(inside.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        }
        if (raw < 0) {
            if (errno != EACCES && errno != EPERM) {
                return std::unexpected(sys_error(inside, "open"));
            }
        }
        const UniqueFd file(raw); // -1: every file system
        if (sync_fs(raw) != 0) {
            return std::unexpected(sys_error(dir, "syncfs"));
        }
        return {};
    }
    if (::fsync(fd.get()) != 0 && errno != EINVAL) {
        return std::unexpected(sys_error(dir, "fsync"));
    }
    return {};
}

FileStamp stamp_from(const struct stat& st) {
    return FileStamp{.dev = static_cast<std::uint64_t>(st.st_dev),
                     .ino = static_cast<std::uint64_t>(st.st_ino),
                     .size = static_cast<std::uint64_t>(st.st_size),
                     .mtime_ns = (static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1'000'000'000) +
                                 st.st_mtim.tv_nsec,
                     .ctime_ns = (static_cast<std::int64_t>(st.st_ctim.tv_sec) * 1'000'000'000) +
                                 st.st_ctim.tv_nsec};
}

std::string temp_name(const std::filesystem::path& target) {
    static constexpr std::string_view kHex = "0123456789abcdef";
    thread_local std::mt19937_64 rng{std::random_device{}()};
    std::string suffix(8, '0');
    auto bits = rng();
    for (auto& c : suffix) {
        c = kHex[bits & 0xfU];
        bits >>= 4U;
    }
    // No longer than a name may be: a target's own may be that long.
    constexpr std::size_t kMaxName = 255;
    const auto name = target.filename().string();
    return std::format(
        ".{}.lol-{}", name.substr(0, simd::utf8_floor(name, kMaxName - 6 - suffix.size())), suffix);
}

} // namespace

int sync_file_system(int fd) noexcept {
    if (fd < 0) {
        ::sync();
        return 0;
    }
    return os::sync_file_system(fd);
}

UniqueFd& UniqueFd::operator=(UniqueFd&& other) noexcept {
    if (this != &other) {
        reset();
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

UniqueFd::~UniqueFd() {
    reset();
}

void UniqueFd::reset() noexcept {
    if (fd_ >= 0) {
        (void)::close(fd_); // close errors on a read-only fd carry no data loss
        fd_ = -1;
    }
}

TempFile::~TempFile() {
    if (mine_) {
        (void)::unlink(path_.c_str()); // what it was for has failed; this only tidies
    }
}

std::string safe_stem(std::string_view id) {
    constexpr std::size_t kMaxStem = 64;
    const bool plain = !id.empty() && id.size() <= kMaxStem && std::ranges::all_of(id, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
    });
    if (plain) {
        return std::string(id);
    }
    // Stable across runs, so the same id always names the same file.
    return std::format("id-{:016x}", hash_bytes(id));
}

bool looks_binary(std::string_view bytes) noexcept {
    return bytes.substr(0, kBinarySniffBytes).find('\0') != std::string_view::npos;
}

std::expected<std::optional<std::string>, std::string>
read_file_upto(const std::filesystem::path& p, std::size_t max_bytes) {
    const UniqueFd fd(::open(p.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd) {
        return std::unexpected(sys_error(p, "open"));
    }
    return read_fd(fd.get(), p, max_bytes);
}

std::optional<FileStamp> stamp_of(const std::filesystem::path& p) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return std::nullopt;
    }
    return stamp_from(st);
}

std::int64_t now_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool racy(const FileStamp& stamp, std::int64_t taken_at_ns) noexcept {
    constexpr std::int64_t kTick = 2'000'000'000; // coarser than any file system's mtime clock
    return taken_at_ns - stamp.mtime_ns < kTick;
}

std::expected<std::string, std::string> read_file(const std::filesystem::path& p,
                                                  std::size_t max_bytes) {
    auto r = read_file_upto(p, max_bytes);
    if (!r) {
        return std::unexpected(r.error());
    }
    std::optional<std::string>& within_cap = *r;
    if (!within_cap) {
        return std::unexpected(
            std::format("{} is over {} bytes (it grew while being read)", p.string(), max_bytes));
    }
    return std::move(*within_cap);
}

std::expected<std::filesystem::path, std::string> resolve_dirs(const std::filesystem::path& p) {
    std::error_code ec;
    const auto abs = std::filesystem::absolute(p, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", p.string(), ec.message()));
    }
    std::filesystem::path at = abs.root_path();
    std::filesystem::path missing; // the first component that does not exist, once one doesn't
    for (const auto& c : abs.relative_path()) {
        if (c.empty() || c == ".") {
            continue;
        }
        if (c == "..") {
            if (!missing.empty()) {
                // The kernel fails here too: `..` of a directory that is not there.
                return std::unexpected(std::format(
                    "cannot resolve {}: {} does not exist", p.string(), missing.string()));
            }
            if (!std::filesystem::is_directory(at, ec)) {
                // ENOTDIR, as the kernel says: `file/..` is not the file's directory.
                return std::unexpected(std::format(
                    "cannot resolve {}: {} is not a directory", p.string(), at.string()));
            }
            at = at.parent_path(); // `at` is canonical: its parent is the real one
            continue;
        }
        at /= c;
        if (missing.empty()) {
            if (auto real = std::filesystem::canonical(at, ec); !ec) {
                at = std::move(real); // a symlink resolves before any later `..`
            } else {
                missing = at;
            }
        }
    }
    return at;
}

std::expected<std::filesystem::path, std::string> write_target(const std::filesystem::path& p) {
    constexpr int kMaxHops = 40; // the kernel's own ELOOP limit
    std::error_code ec;
    std::filesystem::path at = std::filesystem::absolute(p, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", p.string(), ec.message()));
    }
    for (int hop = 0; hop < kMaxHops; ++hop) {
        const auto name = at.filename();
        if (name.empty() || name == "." || name == "..") {
            return resolve_dirs(at); // a directory, not a file to write
        }
        const auto dir = resolve_dirs(at.parent_path());
        if (!dir) {
            return std::unexpected(dir.error());
        }
        auto candidate = *dir / name;
        if (!std::filesystem::is_symlink(candidate, ec)) {
            return candidate;
        }
        auto next = std::filesystem::read_symlink(candidate, ec);
        if (ec) {
            return std::unexpected(
                std::format("{}: cannot resolve symlink: {}", p.string(), ec.message()));
        }
        at = next.is_absolute() ? next : *dir / next;
    }
    return std::unexpected(std::format("{}: too many levels of symbolic links", p.string()));
}

namespace {

// What fills a staged temp file; returns the hash of the bytes it wrote.
using Fill =
    std::function<std::expected<std::uint64_t, std::string>(int fd, const std::filesystem::path&)>;

struct Staged {
    std::filesystem::path target;
    std::filesystem::path tmp;
    std::uint64_t hash = 0;
    bool synced = true;
};

// How a temp file is made: `made` hears its path once it exists, still empty (a batch's journal);
// without `sync` its bytes are not yet on disk and the caller syncs them before the rename.
struct Staging {
    std::function<void(const std::filesystem::path&)> made{};
    bool sync = true;
};

// Best effort, as `cp -p` does: the new file keeps the old one's owner (when lol may set it), its
// extended attributes and so its ACL (`system.posix_acl_access` is one). A file system without
// them, or an attribute lol may not set, leaves the new file as created.
void keep_owner_and_xattrs(const std::filesystem::path& old, const struct stat& st, int fd) {
    // Compared with what the new file got, not with the effective ids: a setgid directory hands
    // its own group to every file made in it.
    struct stat now{};
    if (::fstat(fd, &now) != 0 || now.st_uid != st.st_uid || now.st_gid != st.st_gid) {
        if (::fchown(fd, st.st_uid, st.st_gid) != 0) {
            // Best effort: a file lol may not hand over stays the caller's.
        }
    }
    os::copy_attributes(old, fd);
}

// The new content of `p` in a temp file beside where it lands (O_EXCL, the old mode or `only`,
// fsynced unless `how` leaves that to the caller): renaming it in is the only step left. A symlink
// chain is followed to its final target; a file with more than one hard link is refused.
std::expected<Staged, std::string> stage_file(const std::filesystem::path& p,
                                              std::optional<mode_t> only,
                                              const Fill& fill,
                                              const Staging& how = {}) {
    const auto followed = write_target(p);
    if (!followed) {
        return std::unexpected(followed.error());
    }
    const auto& target = *followed;
    struct stat st{};
    const bool exists = ::stat(target.c_str(), &st) == 0;
    if (!exists && errno != ENOENT) {
        return std::unexpected(sys_error(target, "stat"));
    }
    if (exists && st.st_nlink > 1) {
        // A rename would detach this name from the other links, and rewriting the shared inode in
        // place loses the old bytes of every link if lol dies mid-write. Neither is what was asked.
        return std::unexpected(std::format(
            "{} has {} hard links; lol does not rewrite a shared inode (renaming would split it "
            "from the other links, and a write cut short would damage all of them). To change only "
            "this name, give it its own copy first: copy it with `cp -p` to a name in the same "
            "directory that does not exist yet (`mktemp` makes one), `mv` that copy over this "
            "name, then write again; the file is unchanged",
            target.string(),
            st.st_nlink));
    }
    auto tmp = target.parent_path() / temp_name(target);
    const mode_t mode = only.value_or(exists ? (st.st_mode & 07777) : 0666);
    UniqueFd fd(::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode));
    if (!fd) {
        return std::unexpected(sys_error(tmp, "create"));
    }
    TempFile made(tmp);
    if (how.made) {
        how.made(tmp);
    }
    if (only) {
        // The umask may have taken bits from the owner. Best effort: a file system without modes
        // still gets the file.
        static_cast<void>(::fchmod(fd.get(), *only));
    } else if (exists && ::fchmod(fd.get(), mode) != 0) {
        return std::unexpected(sys_error(tmp, "chmod"));
    }
    if (exists && !only) {
        keep_owner_and_xattrs(target, st, fd.get());
    }
    auto hash = fill(fd.get(), tmp);
    if (!hash) {
        return std::unexpected(hash.error());
    }
    // Whoever syncs it later opens it again: a mode that shuts its owner out leaves only now.
    struct stat as_made{};
    const bool sync = how.sync || ::fstat(fd.get(), &as_made) != 0 ||
                      (as_made.st_mode & (S_IRUSR | S_IWUSR)) == 0;
    if (sync && ::fsync(fd.get()) != 0) {
        return std::unexpected(sys_error(tmp, "fsync"));
    }
    if (::close(fd.release()) != 0) {
        return std::unexpected(sys_error(tmp, "close"));
    }
    made.keep();
    return Staged{.target = target, .tmp = std::move(tmp), .hash = *hash, .synced = sync};
}

std::expected<void, std::string> install(const Staged& staged,
                                         const SyncFs& sync_fs = sync_file_system) {
    TempFile staged_file(staged.tmp);
    if (::rename(staged.tmp.c_str(), staged.target.c_str()) != 0) {
        return std::unexpected(sys_error(staged.target, "rename"));
    }
    staged_file.keep();
    if (auto synced = sync_dir(staged.target.parent_path(), staged.target, sync_fs); !synced) {
        return std::unexpected(std::format("{} was written, but making it durable failed: {}",
                                           staged.target.string(),
                                           synced.error()));
    }
    return {};
}

Fill whole(std::string_view content) {
    return
        [content](int fd,
                  const std::filesystem::path& tmp) -> std::expected<std::uint64_t, std::string> {
            if (auto w = write_all(fd, content, tmp); !w) {
                return std::unexpected(w.error());
            }
            return hash_bytes(content);
        };
}

// The source with the splices applied, streamed through a bounded buffer: its pieces are written
// together (one write each was 1.8 million of them for a rename across 3,000 files).
Fill spliced(const ByteSource& source, std::span<const Splice> splices) {
    return [&source, splices](
               int fd,
               const std::filesystem::path& tmp) -> std::expected<std::uint64_t, std::string> {
        constexpr std::size_t kHeld = 256UZ * 1024;
        Hasher hasher;
        std::string held;
        const auto flush = [&]() -> std::expected<void, std::string> {
            auto written = write_all(fd, held, tmp);
            held.clear();
            return written;
        };
        const auto put = [&](std::string_view bytes) -> std::expected<void, std::string> {
            hasher.update(bytes);
            if (held.size() + bytes.size() > kHeld) {
                if (auto flushed = flush(); !flushed) {
                    return flushed;
                }
            }
            if (bytes.size() > kHeld) {
                return write_all(fd, bytes, tmp);
            }
            held += bytes;
            return {};
        };
        const std::uint64_t size = source.fd >= 0 ? source.size : source.bytes.size();
        std::vector<char> buf;
        const auto copy = [&](std::uint64_t from,
                              std::uint64_t to) -> std::expected<void, std::string> {
            if (source.fd < 0) {
                return put(source.bytes.substr(from, to - from));
            }
            constexpr std::size_t kChunk = 1024UZ * 1024;
            buf.resize(kChunk);
            while (from < to) {
                const auto want =
                    static_cast<std::size_t>(std::min<std::uint64_t>(kChunk, to - from));
                const auto n = ::pread(source.fd, buf.data(), want, static_cast<off_t>(from));
                if (n < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return std::unexpected(sys_error(tmp, "pread"));
                }
                if (n == 0) {
                    return std::unexpected(std::format(
                        "{}: the file being edited shrank while it was rewritten; nothing was "
                        "changed, read it again",
                        tmp.string()));
                }
                if (auto w = put(std::string_view(buf.data(), static_cast<std::size_t>(n))); !w) {
                    return w;
                }
                from += static_cast<std::uint64_t>(n);
            }
            return {};
        };
        std::uint64_t at = 0;
        for (const auto& s : splices) {
            if (s.begin < at || s.end < s.begin || s.end > size) {
                return std::unexpected(std::format("{}: splices out of order", tmp.string()));
            }
            if (auto c = copy(at, s.begin); !c) {
                return std::unexpected(c.error());
            }
            if (auto w = put(s.with); !w) {
                return std::unexpected(w.error());
            }
            at = s.end;
        }
        if (auto c = copy(at, size); !c) {
            return std::unexpected(c.error());
        }
        if (auto flushed = flush(); !flushed) {
            return std::unexpected(flushed.error());
        }
        return hasher.digest();
    };
}

std::expected<void, std::string> replace_file(const std::filesystem::path& p,
                                              std::string_view content,
                                              std::optional<mode_t> only,
                                              const SyncFs& sync_fs = sync_file_system) {
    auto staged = stage_file(p, only, whole(content));
    if (!staged) {
        return std::unexpected(staged.error());
    }
    return install(*staged, sync_fs);
}

} // namespace

std::expected<void, std::string>
write_atomic(const std::filesystem::path& p, std::string_view content, const SyncFs& sync_fs) {
    return replace_file(p, content, std::nullopt, sync_fs);
}

std::expected<void, std::string> write_private(const std::filesystem::path& p,
                                               std::string_view content) {
    return replace_file(p, content, 0600);
}

std::string readable_stem(std::string_view id) {
    constexpr std::size_t kLongest = 64;
    std::string out(id.substr(0, kLongest));
    std::ranges::replace_if(
        out,
        [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '_' && c != '-';
        },
        '_');
    return out;
}

std::expected<std::filesystem::path, std::string>
create_private_unique(const std::filesystem::path& root,
                      const std::filesystem::path& rel_dir,
                      std::string_view stem,
                      std::string_view content,
                      std::string_view extension) {
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec) {
        return std::unexpected(std::format("cannot create {}: {}", root.string(), ec.message()));
    }
    UniqueFd dir(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!dir) {
        return std::unexpected(sys_error(root, "open"));
    }
    auto at = root;
    for (const auto& part : rel_dir) {
        const auto name = part.string();
        if (name.empty() || name == ".") {
            continue;
        }
        at /= part;
        if (name == "..") {
            return std::unexpected(std::format("{}: `..` is not allowed", at.string()));
        }
        if (::mkdirat(dir.get(), name.c_str(), 0700) != 0 && errno != EEXIST) {
            return std::unexpected(sys_error(at, "create"));
        }
        UniqueFd next(
            ::openat(dir.get(), name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!next) {
            if (errno == ELOOP || errno == ENOTDIR) {
                return std::unexpected(
                    std::format("{} is a symlink or not a directory; refusing to write through it",
                                at.string()));
            }
            return std::unexpected(sys_error(at, "open"));
        }
        dir = std::move(next);
    }
    for (unsigned n = 1; n < 100000; ++n) {
        const auto name = std::format("{}-{}{}", stem, n, extension);
        auto path = at / name;
        UniqueFd fd(::openat(
            dir.get(), name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (!fd) {
            if (errno == EEXIST) {
                continue;
            }
            return std::unexpected(sys_error(path, "create"));
        }
        // 0600 whatever the umask: a spill can hold output read from a private file.
        auto written = ::fchmod(fd.get(), 0600) == 0 ? write_all(fd.get(), content, path)
                                                     : std::unexpected(sys_error(path, "chmod"));
        if (written && ::close(fd.release()) != 0) {
            written = std::unexpected(sys_error(path, "close"));
        }
        if (!written) {
            static_cast<void>(::unlinkat(dir.get(), name.c_str(), 0)); // already failing
            return std::unexpected(std::move(written.error()));
        }
        return path;
    }
    return std::unexpected(std::format("no free name for {} in {}", stem, at.string()));
}

namespace {

// A journal's own file ends in this. It is fields that each end in a NUL: its mark, then four for
// each thing its batch made (Made); kComplete as the first of four says that every file is in.
constexpr std::string_view kJournalExt = ".journal";
constexpr std::string_view kComplete = "complete";

// A temp file or a backup, and how to tell it from another file that has its name by now.
struct Made {
    std::string_view id; // its device and inode
    std::string_view path;
    std::string_view target; // of a backup: whose old content it is; empty: a temp file
    std::string_view by;     // of a backup: the version of the file that takes the target's place
};

std::string record(const Made& made) {
    std::string out;
    for (const auto field : {made.id, made.path, made.target, made.by}) {
        out += field;
        out += '\0';
    }
    return out;
}

std::string id_of(const std::optional<FileStamp>& s) {
    return s ? std::format("{}:{}", s->dev, s->ino) : std::string();
}

// A file and the bytes in it (their hash): a rename keeps both.
std::string version_of(const std::optional<FileStamp>& s, std::uint64_t hash) {
    return std::format("{}:{}", id_of(s), hash);
}

// Of what is at `p` now; empty: nothing, no regular file (a link to one neither), or unreadable.
std::string version_of(const std::filesystem::path& p) {
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return {};
    }
    const auto now = digest_file(p);
    return now ? version_of(now->stamp, now->hash) : std::string();
}

enum class PutBack : std::uint8_t {
    done,
    kept,   // the target is not as the batch left it, or cannot be swapped: both files stay
    failed, // not now
};

// After the swap: `out` is what was in the target's place. As the batch had put it there (`by`) it
// is deleted; anything else is someone's save and goes back in.
PutBack finish_swap(const std::filesystem::path& out,
                    const std::filesystem::path& target,
                    std::string_view by) {
    if (version_of(out) == by) {
        return ::unlink(out.c_str()) == 0 ? PutBack::done : PutBack::failed;
    }
    return os::swap_files(out, target) ? PutBack::kept : PutBack::failed;
}

// Gives a target its old content back. A rename over it would lose a save made since it was looked
// at, so it is swapped with its backup and looked at again once it is out.
PutBack put_back(const std::filesystem::path& backup,
                 const std::filesystem::path& target,
                 std::string_view by) {
    if (version_of(target) != by) {
        return PutBack::kept;
    }
    if (!os::swap_files(backup, target)) {
        // The file system (or a kernel or a sandbox) knows no swap: no later try will do better.
        return errno == EINVAL || errno == ENOSYS ? PutBack::kept : PutBack::failed;
    }
    return finish_swap(backup, target, by);
}

// The whole records of a journal; one that a kill cut short tells of nothing yet.
std::vector<Made> records_in(std::string_view journal) {
    std::vector<Made> out;
    std::array<std::string_view, 4> fields;
    for (std::size_t n = 0;; ++n) {
        const auto nul = journal.find('\0');
        if (nul == std::string_view::npos) {
            return out;
        }
        fields.at(n % 4) = journal.substr(0, nul);
        journal.remove_prefix(nul + 1);
        if (n % 4 == 3) {
            out.push_back(
                {.id = fields[0], .path = fields[1], .target = fields[2], .by = fields[3]});
        }
    }
}

// Settles what a dead batch left: a complete one loses its backups, any other never was, and each
// file it had replaced gets its old content back. A file someone has worked on since (or deleted)
// stays as it is, and its backup beside it: it may be the only copy. false: a file could not be put
// back now.
bool settle(std::span<const Made> made) {
    const bool complete = std::ranges::contains(made, kComplete, &Made::id);
    bool settled = true;
    for (const auto& m : made) {
        const std::filesystem::path path(m.path);
        const std::filesystem::path target(m.target);
        const auto there = id_of(stamp_of(path));
        if (there.empty()) {
            continue; // renamed in or tidied then
        }
        const bool old_in = !m.target.empty() && id_of(stamp_of(target)) == m.id;
        auto put = PutBack::done;
        if (there == m.id) {
            if (m.target.empty() || complete || old_in) {
                (void)::unlink(path.c_str());
            } else {
                put = put_back(path, target, m.by);
            }
        } else if (old_in && !complete) { // a sweep was killed right after its swap
            put = finish_swap(path, target, m.by);
        }
        settled = put != PutBack::failed && settled;
    }
    return settled;
}

// The journal's lock, for as long as `fd` is open; the kernel lets go of it however lol dies.
// false: another process holds it, or the file was swept away between its open and its lock.
bool lock_journal(int fd) {
    struct stat st{};
    return ::flock(fd, LOCK_EX | LOCK_NB) == 0 && ::fstat(fd, &st) == 0 && st.st_nlink == 1 &&
           S_ISREG(st.st_mode) && st.st_uid == ::geteuid();
}

// What a journal starts with: its own device and inode, which no file that came with a checkout can
// know, and no copy has.
std::string journal_mark(int fd) {
    struct stat st{};
    return ::fstat(fd, &st) == 0 ? std::format("{}:{}", st.st_dev, st.st_ino) + '\0'
                                 : std::string();
}

std::expected<UniqueFd, std::string> open_to_sync(const std::filesystem::path& p) {
    UniqueFd fd(::open(p.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!fd && (errno == EACCES || errno == EPERM)) { // a write-only file
        fd = UniqueFd(::open(p.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW));
    }
    if (!fd) {
        return std::unexpected(sys_error(p, "open"));
    }
    return fd;
}

// Whether one syncfs costs less than an fsync of each of `count` files or directories (it also
// writes what others left unwritten there), and can be trusted to report a failed write.
bool one_sync_for(std::size_t count) {
    constexpr std::size_t kSyncfsFrom = 16;
    return count >= kSyncfsFrom && os::sync_file_system_reports_errors();
}

// One syncfs for each file system that holds any of the files.
std::expected<void, std::string> sync_file_systems(std::span<const std::filesystem::path> files) {
    std::set<dev_t> synced;
    for (const auto& f : files) {
        struct stat st{};
        if (::lstat(f.c_str(), &st) != 0) {
            return std::unexpected(sys_error(f, "stat"));
        }
        if (!synced.insert(st.st_dev).second) {
            continue;
        }
        const auto fd = open_to_sync(f);
        if (!fd) {
            return std::unexpected(fd.error());
        }
        if (os::sync_file_system(fd->get()) != 0) {
            return std::unexpected(sys_error(f, "syncfs"));
        }
    }
    return {};
}

} // namespace

FileBatch::~FileBatch() {
    for (const auto& s : staged_) {
        (void)::unlink(s.tmp.c_str()); // never committed: only tidies
    }
    if (journal_) {
        (void)::unlink(journal_path_.c_str()); // everything it named is gone
    }
}

void FileBatch::sweep(const std::filesystem::path& journal_dir) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(journal_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        const auto& path = it->path();
        if (path.extension() != kJournalExt) {
            continue;
        }
        const UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        if (!fd || !lock_journal(fd.get())) {
            continue; // its lol is alive, or it is none of ours
        }
        const auto held = read_fd(fd.get(), path, kMaxJournalBytes);
        const auto text = held ? *held : std::nullopt;
        if (!text) {
            continue; // unreadable now: the next sweep tries again
        }
        const auto mark = journal_mark(fd.get());
        if (mark.empty() || (!text->empty() && !text->starts_with(mark))) {
            continue; // no journal of lol's: it proves nothing about the files it names
        }
        if (text->empty() || settle(records_in(std::string_view(*text).substr(mark.size())))) {
            (void)::unlink(path.c_str());
        }
    }
}

// Best effort: a scratch dir that cannot be written costs only what a sweep does after a kill -9,
// never the edit that was asked for. A journal that misses a record is worse than none, so it goes.
void FileBatch::note(std::string_view records, bool durable) {
    if (!journal_ && !journal_dir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(journal_dir_, ec);
        sweep(journal_dir_);
        // A sweep of another lol may take a new journal before it is locked: then another.
        for (int tries = 0; tries < 8 && !journal_; ++tries) {
            journal_path_ = journal_dir_ / (temp_name("batch") + std::string(kJournalExt));
            UniqueFd fd(::open(
                journal_path_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC, 0600));
            if (!fd) {
                break;
            }
            if (lock_journal(fd.get()) &&
                write_all(fd.get(), journal_mark(fd.get()), journal_path_)) {
                journal_ = std::move(fd);
            } else {
                (void)::unlink(journal_path_.c_str()); // never locked: no sweep would trust it
            }
        }
        if (!journal_) {
            journal_dir_.clear(); // not tried again for each file
        }
    }
    if (journal_ && (!write_all(journal_.get(), records, journal_path_) ||
                     (durable && ::fsync(journal_.get()) != 0))) {
        (void)::unlink(journal_path_.c_str());
        journal_ = UniqueFd();
        journal_dir_.clear();
    }
}

std::expected<void, std::string> FileBatch::stage(const std::filesystem::path& p,
                                                  const ByteSource& source,
                                                  std::span<const Splice> splices,
                                                  const std::optional<FileStamp>& before) {
    note({}); // opens the journal: what a dead batch left is swept before anything is made here
    auto staged = stage_file(
        p,
        std::nullopt,
        spliced(source, splices),
        Staging{.made =
                    [this](const std::filesystem::path& tmp) {
                        const auto id = id_of(stamp_of(tmp));
                        note(record({.id = id, .path = tmp.native(), .target = {}, .by = {}}));
                    },
                .sync = false});
    if (!staged) {
        return std::unexpected(staged.error());
    }
    staged_.push_back(Staged{.target = staged->target,
                             .tmp = staged->tmp,
                             .hash = staged->hash,
                             .before = before,
                             .synced = staged->synced});
    return {};
}

// Every staged byte on disk.
std::expected<void, std::string> FileBatch::sync() const {
    std::vector<std::filesystem::path> files;
    files.reserve(staged_.size());
    for (const auto& s : staged_) {
        if (!s.synced) {
            files.push_back(s.tmp);
        }
    }
    if (one_sync_for(files.size())) {
        return sync_file_systems(files);
    }
    for (const auto& f : files) {
        const auto fd = open_to_sync(f);
        if (!fd) {
            return std::unexpected(fd.error());
        }
        if (::fsync(fd->get()) != 0) {
            return std::unexpected(sys_error(f, "fsync"));
        }
    }
    return {};
}

std::expected<std::vector<Written>, std::string> FileBatch::commit() {
    // Each old inode keeps a second name until every new file is in, so a failed rename puts the
    // ones before it back (put_back), and a sweep does the same for a batch that was killed. All of
    // them are in the journal, on disk, before the first is made. A batch of one needs none: its
    // rename is all or nothing by itself. A new file (no `before`) has no old one, and a sweep
    // leaves it.
    std::vector<std::filesystem::path> backups(staged_.size());
    std::vector<std::string> by(staged_.size()); // the version that takes each target's place
    const bool many = staged_.size() > 1;
    if (many) {
        std::string records;
        for (std::size_t i = 0; i < staged_.size(); ++i) {
            const auto& s = staged_[i];
            by[i] = version_of(stamp_of(s.tmp), s.hash);
            if (s.before) {
                backups[i] = s.target.parent_path() / temp_name(s.target);
                const auto id = id_of(s.before);
                records += record({.id = id,
                                   .path = backups[i].native(),
                                   .target = s.target.native(),
                                   .by = by[i]});
            }
        }
        note(records, true);
    }
    if (auto synced = sync(); !synced) {
        return std::unexpected(std::format("{}; no file was changed", synced.error()));
    }

    struct Backup {
        std::filesystem::path target;
        std::filesystem::path saved; // empty: the target did not exist
        std::string by;
    };

    std::vector<Backup> done;
    // Puts back every file already replaced; returns the ones it did not (saved by someone since, a
    // file system that cannot swap, a disk error), each with where its old content still is.
    const auto undo = [&] {
        std::vector<std::string> stuck;
        for (auto it = done.rbegin(); it != done.rend(); ++it) {
            const bool back =
                it->saved.empty()
                    ? version_of(it->target) == it->by && ::unlink(it->target.c_str()) == 0
                    : put_back(it->saved, it->target, it->by) == PutBack::done;
            if (!back) {
                stuck.push_back(
                    it->saved.empty()
                        ? std::format("{} (new; read it before you delete it)", it->target.string())
                        : std::format("{} (its old content is at {})",
                                      it->target.string(),
                                      it->saved.string()));
            }
        }
        return stuck;
    };
    std::string failure;
    for (std::size_t i = 0; i < staged_.size(); ++i) {
        const auto& s = staged_[i];
        // Compared before the link below, which moves the ctime of the file it names.
        if (stamp_of(s.target) != s.before) {
            failure = std::format("{} changed on disk while its new content was prepared (saved "
                                  "by someone else); read it again, then repeat the call",
                                  s.target.string());
            break;
        }
        std::filesystem::path saved;
        if (!backups[i].empty()) {
            saved = backups[i];
            if (::link(s.target.c_str(), saved.c_str()) != 0) {
                failure = sys_error(s.target, "link (to keep the old file until the batch is in)");
                break;
            }
        }
        if (::rename(s.tmp.c_str(), s.target.c_str()) != 0) {
            failure = sys_error(s.target, "rename");
            if (!saved.empty()) {
                (void)::unlink(saved.c_str());
            }
            break;
        }
        done.push_back(
            Backup{.target = s.target, .saved = std::move(saved), .by = std::move(by[i])});
    }
    if (!failure.empty()) {
        const auto stuck = undo();
        if (stuck.empty()) {
            return std::unexpected(
                std::format("{}; {} changed",
                            failure,
                            staged_.size() == 1 ? "it was not" : "no file of the batch was"));
        }
        std::string list;
        for (const auto& each : stuck) {
            list += std::format("\n  {}", each);
        }
        return std::unexpected(std::format(
            "{}; {} files of the batch could not be put back:{}", failure, stuck.size(), list));
    }
    if (many) { // from here on a sweep only tidies
        note(record({.id = kComplete, .path = {}, .target = {}, .by = {}}), true);
    }
    std::vector<Written> out;
    std::map<std::filesystem::path, std::filesystem::path> dirs; // → one file renamed into it
    for (std::size_t i = 0; i < staged_.size(); ++i) {
        if (!done[i].saved.empty()) {
            (void)::unlink(done[i].saved.c_str()); // the old inode, kept only for an undo
        }
        dirs.emplace(staged_[i].target.parent_path(), staged_[i].target);
        out.push_back(Written{.path = staged_[i].target,
                              .hash = staged_[i].hash,
                              .stamp = stamp_of(staged_[i].target)});
    }
    staged_.clear();
    std::expected<void, std::string> synced;
    if (one_sync_for(dirs.size())) {
        std::vector<std::filesystem::path> insides;
        std::ranges::copy(dirs | std::views::values, std::back_inserter(insides));
        synced = sync_file_systems(insides);
    } else {
        for (const auto& [d, inside] : dirs) {
            if (synced = sync_dir(d, inside); !synced) {
                break;
            }
        }
    }
    if (!synced) {
        return std::unexpected(std::format(
            "the files were written, but making them durable failed: {}", synced.error()));
    }
    return out;
}

std::expected<Written, std::string> replace_one(const std::filesystem::path& journal_dir,
                                                const std::filesystem::path& p,
                                                const ByteSource& source,
                                                std::span<const Splice> splices,
                                                const std::optional<FileStamp>& before) {
    FileBatch batch(journal_dir);
    if (auto staged = batch.stage(p, source, splices, before); !staged) {
        return std::unexpected(staged.error());
    }
    auto written = batch.commit();
    if (!written) {
        return std::unexpected(written.error());
    }
    return std::move(written->front());
}

namespace {

// A fault on a mapping (the file was truncated under it) jumps back to the guarded call that
// touched it, on the thread that faulted. Any other SIGBUS goes to whoever handled it before
// (a sanitizer), or kills the process as it would have.
struct BusGuard {
    sigjmp_buf jump{};
    const char* lo = nullptr;
    const char* hi = nullptr;
};

thread_local BusGuard* t_bus =
    nullptr;                       // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
struct sigaction g_previous_bus{}; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

void on_bus(int sig, siginfo_t* info, void* context) {
    const auto* at = static_cast<const char*>(info->si_addr);
    if (BusGuard* g = t_bus; g != nullptr && at >= g->lo && at < g->hi) {
        siglongjmp(g->jump, 1); // NOLINT(cert-err52-cpp): the only way out of a fault
    }
    if ((g_previous_bus.sa_flags & SA_SIGINFO) != 0 && g_previous_bus.sa_sigaction != nullptr) {
        g_previous_bus.sa_sigaction(sig, info, context);
        return;
    }
    if (g_previous_bus.sa_handler != SIG_DFL && g_previous_bus.sa_handler != SIG_IGN) {
        g_previous_bus.sa_handler(sig);
        return;
    }
    (void)::signal(SIGBUS, SIG_DFL);
    (void)::raise(SIGBUS);
}

void install_bus_handler() {
    static std::once_flag once;
    std::call_once(once, [] {
        struct sigaction sa{};
        sa.sa_sigaction = on_bus;
        // NODEFER: the jump leaves the handler without restoring the mask, so SIGBUS must never
        // be blocked while it runs.
        sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        (void)::sigaction(SIGBUS, &sa, &g_previous_bus);
    });
}

// Runs fn(arg) with faults on [lo, hi) turned into `false`. fn must hold nothing that needs a
// destructor across a touch of the range: the jump skips its frame.
bool guarded(const char* lo, const char* hi, void (*fn)(void*), void* arg) noexcept {
    BusGuard g;
    g.lo = lo;
    g.hi = hi;
    BusGuard* const outer = t_bus;
    if (sigsetjmp(g.jump, 0) != 0) { // NOLINT(cert-err52-cpp)
        t_bus = outer;
        return false;
    }
    t_bus = &g;
    fn(arg);
    t_bus = outer;
    return true;
}

constexpr std::uint64_t kWindow = 4UZ * 1024 * 1024;

std::string shrank(const std::filesystem::path& p) {
    return std::format("{} shrank while it was read (truncated by another process); read it again",
                       p.string());
}

} // namespace

std::expected<MappedFile, std::string> MappedFile::open(const std::filesystem::path& p) {
    install_bus_handler();
    MappedFile m;
    m.path_ = p;
    // O_NONBLOCK: a FIFO that took the file's place is refused below, not waited on.
    m.fd_ = UniqueFd(::open(p.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    if (!m.fd_) {
        return std::unexpected(sys_error(p, "open"));
    }
    struct stat st{};
    if (::fstat(m.fd_.get(), &st) != 0) {
        return std::unexpected(sys_error(p, "stat"));
    }
    if (!S_ISREG(st.st_mode)) {
        return std::unexpected(std::format("{} is not a regular file", p.string()));
    }
    m.stamp_ = stamp_from(st);
    m.size_ = static_cast<std::uint64_t>(st.st_size);
    if (m.size_ == 0) {
        return m;
    }
    void* at = ::mmap(nullptr, m.size_, PROT_READ, os::kMapToRead, m.fd_.get(), 0);
    if (at == MAP_FAILED) {
        return std::unexpected(sys_error(p, "mmap"));
    }
    m.data_ = static_cast<const char*>(at);
    return m;
}

MappedFile::MappedFile(MappedFile&& other) noexcept
    : path_(std::move(other.path_))
    , fd_(std::move(other.fd_))
    , data_(std::exchange(other.data_, nullptr))
    , size_(std::exchange(other.size_, 0))
    , stamp_(other.stamp_) {
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
    if (this != &other) {
        unmap();
        path_ = std::move(other.path_);
        fd_ = std::move(other.fd_);
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
        stamp_ = other.stamp_;
    }
    return *this;
}

MappedFile::~MappedFile() {
    unmap();
}

void MappedFile::unmap() noexcept {
    if (data_ != nullptr) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): munmap takes void*
        (void)::munmap(const_cast<char*>(data_), size_);
        data_ = nullptr;
    }
}

std::expected<void, std::string>
MappedFile::scan_raw(std::uint64_t from, std::uint64_t to, RawVisit visit, void* state) const {
    to = std::min(to, size_);
    while (from < to) {
        const auto end = std::min(to, (from / kWindow + 1) * kWindow);

        struct Call {
            RawVisit visit;
            void* state;
            std::string_view window;
            std::uint64_t at;
        } call{visit, state, std::string_view(data_ + from, end - from), from};

        const bool ok = guarded(
            data_,
            data_ + size_,
            [](void* c) {
                auto* self = static_cast<Call*>(c);
                self->visit(self->state, self->window, self->at);
            },
            &call);
        if (!ok) {
            return std::unexpected(shrank(path_));
        }
        // The window's pages go back: the page cache keeps them, this process's RSS does not.
        release(from, end);
        from = end;
    }
    return {};
}

std::expected<std::size_t, std::string> MappedFile::copy_into(std::uint64_t offset,
                                                              std::span<char> out) const {
    if (offset >= size_) {
        return 0UZ;
    }

    struct Call {
        char* dst;
        const char* src;
        std::size_t n;
    } call{out.data(),
           data_ + offset,
           static_cast<std::size_t>(std::min<std::uint64_t>(out.size(), size_ - offset))};

    const bool ok = guarded(
        data_,
        data_ + size_,
        [](void* c) {
            auto* self = static_cast<Call*>(c);
            std::memcpy(self->dst, self->src, self->n);
        },
        &call);
    if (!ok) {
        return std::unexpected(shrank(path_));
    }
    return call.n;
}

std::expected<std::string, std::string> MappedFile::copy(std::uint64_t offset,
                                                         std::size_t n) const {
    std::string out(offset >= size_ ? 0 : std::min<std::uint64_t>(n, size_ - offset), '\0');
    auto got = copy_into(offset, out);
    if (!got) {
        return std::unexpected(got.error());
    }
    return out;
}

std::expected<std::uint64_t, std::string> MappedFile::find(std::string_view needle,
                                                           std::uint64_t from) const {
    if (needle.empty() || from >= size_) {
        return npos;
    }
    // Windows overlap by the needle less one byte, so a match across a boundary is found; each
    // window's pages go back once it is searched.
    while (from + needle.size() <= size_) {
        const auto end = std::min(size_, from + kWindow + needle.size() - 1);

        struct Call {
            std::string_view span;
            std::string_view needle;
            std::size_t found;
        } call{std::string_view(data_ + from, end - from), needle, simd::kNpos};

        const bool ok = guarded(
            data_,
            data_ + size_,
            [](void* c) {
                auto* self = static_cast<Call*>(c);
                self->found = simd::find_literal(self->span, self->needle);
            },
            &call);
        if (!ok) {
            return std::unexpected(shrank(path_));
        }
        if (call.found != simd::kNpos) {
            // Only what was scanned goes back: the next line is usually in the same page.
            release(from, from + call.found);
            return from + call.found;
        }
        release(from, end);
        if (end == size_) {
            break;
        }
        from = end - (needle.size() - 1);
    }
    return npos;
}

void MappedFile::release(std::uint64_t from, std::uint64_t to) const noexcept {
    const auto page = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
    const auto lo = from / page * page;
    const auto hi = to >= size_ ? size_ : to / page * page;
    if (hi > lo) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): madvise takes void*
        (void)::madvise(const_cast<char*>(data_) + lo, hi - lo, MADV_DONTNEED);
    }
}

namespace {

// Calls on_newline(offset) for each '\n' of `window`, found with the SIMD byte scan.
template <class F>
void for_each_newline(std::string_view window, F&& on_newline) {
    for (std::size_t pos = 0; pos < window.size();) {
        const auto nl = simd::find_byte(window.substr(pos), '\n');
        if (nl == simd::kNpos) {
            return;
        }
        on_newline(pos + nl);
        pos += nl + 1;
    }
}

// One index per file (device and inode), the 8 most recently used kept: a new stamp of the same
// file replaces its old index instead of sitting beside it.
struct IndexCache {
    struct Slot {
        std::shared_ptr<const LineIndex> index;
        std::int64_t built_at = 0;
    };

    std::mutex mutex;
    Lru<Slot> slots{8};
};

std::string file_key(const FileStamp& stamp) {
    return std::format("{}:{}", stamp.dev, stamp.ino);
}

IndexCache& index_cache() {
    static IndexCache c;
    return c;
}

} // namespace

std::expected<std::shared_ptr<const LineIndex>, std::string> line_index(const MappedFile& file) {
    auto& cache = index_cache();
    {
        const std::scoped_lock lock(cache.mutex);
        if (const auto* slot = cache.slots.touch(file_key(file.stamp()));
            slot != nullptr && slot->index->stamp == file.stamp() &&
            !racy(file.stamp(), slot->built_at)) {
            return slot->index;
        }
    }
    auto index = std::make_shared<LineIndex>();
    index->stamp = file.stamp();
    index->starts.push_back(0);
    Hasher hasher;
    std::uint64_t newlines = 0;
    auto scanned = file.scan(0, file.size(), [&](std::string_view window, std::uint64_t at) {
        hasher.update(window);
        for_each_newline(window, [&](std::size_t nl) {
            if (++newlines % LineIndex::kStride == 0) {
                index->starts.push_back(at + nl + 1);
            }
        });
    });
    if (!scanned) {
        return std::unexpected(scanned.error());
    }
    index->hash = hasher.digest();
    // A last line without its newline is a line too.
    std::uint64_t tail = 0;
    if (file.size() > 0) {
        auto last = file.copy(file.size() - 1, 1);
        if (!last) {
            return std::unexpected(last.error());
        }
        tail = *last == "\n" ? 0 : 1;
    }
    index->lines = newlines + tail;
    std::shared_ptr<const LineIndex> done = std::move(index);
    const std::scoped_lock lock(cache.mutex);
    cache.slots.put(file_key(done->stamp), IndexCache::Slot{.index = done, .built_at = now_ns()});
    return done;
}

std::expected<std::string, std::string> head_of(const MappedFile& file, std::size_t n) {
    auto head = file.copy(0, n);
    if (!head || head->contains('\n') || head->size() == file.size()) {
        return head;
    }
    auto nl = file.find("\n", head->size());
    if (!nl) {
        return std::unexpected(nl.error());
    }
    if (*nl != MappedFile::npos) {
        std::array<char, 1> before{};
        if (auto got = file.copy_into(*nl - 1, before); !got) {
            return std::unexpected(got.error());
        }
        *head += before[0] == '\r' ? "\r\n" : "\n";
    }
    return head;
}

std::expected<std::uint64_t, std::string>
line_of(const MappedFile& file, const LineIndex& index, std::uint64_t offset) {
    const auto after = std::ranges::upper_bound(index.starts, offset);
    const auto k = static_cast<std::uint64_t>(after - index.starts.begin()) - 1;
    std::uint64_t line = k * LineIndex::kStride + 1;
    auto scanned = file.scan(index.starts[k], offset, [&](std::string_view window, std::uint64_t) {
        for_each_newline(window, [&](std::size_t) { ++line; });
    });
    if (!scanned) {
        return std::unexpected(scanned.error());
    }
    return line;
}

std::expected<Digest, std::string> digest_file(const std::filesystem::path& p) {
    const auto stamp = stamp_of(p);
    if (stamp && stamp->size <= kMapAboveBytes) {
        auto bytes = read_file(p, kMapAboveBytes * 2);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        return Digest{.hash = hash_bytes(*bytes), .stamp = *stamp};
    }
    auto file = MappedFile::open(p);
    if (!file) {
        return std::unexpected(file.error());
    }
    auto index = line_index(*file);
    if (!index) {
        return std::unexpected(index.error());
    }
    return Digest{.hash = (*index)->hash, .stamp = file->stamp()};
}

std::filesystem::path real_key(const std::filesystem::path& path) {
    std::error_code ec;
    auto abs = std::filesystem::absolute(path, ec).lexically_normal();
    return std::filesystem::weakly_canonical(abs, ec).lexically_normal();
}

std::string lock_key(const std::filesystem::path& path) {
    // An existing file is its inode: two hard links to it are one lock.
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0) {
        return std::format("inode {}:{}", st.st_dev, st.st_ino);
    }
    return "path " + real_key(path).string();
}

PathLocks::Guard::Guard(PathLocks& owner, std::string key, std::shared_ptr<std::mutex> m)
    : owner_(owner), key_(std::move(key)), mutex_(std::move(m)), lock_(*mutex_) {
}

PathLocks::Guard::~Guard() {
    lock_.unlock();
    mutex_.reset();
    owner_.release(key_);
}

std::unique_ptr<PathLocks::Guard> PathLocks::lock_one(std::string key) {
    std::shared_ptr<std::mutex> m;
    {
        const std::scoped_lock lock(mutex_);
        auto& slot = locks_[key];
        m = slot.lock();
        if (!m) {
            m = std::make_shared<std::mutex>();
            slot = m;
        }
    }
    return std::make_unique<Guard>(*this, std::move(key), std::move(m));
}

PathLocks::Held PathLocks::lock(const std::filesystem::path& path) {
    return lock_all(std::span(&path, 1));
}

PathLocks::Held PathLocks::lock_all(std::span<const std::filesystem::path> paths) {
    // The name stays one lock across a rename that replaces its inode; the inode joins every hard
    // link of it. Taken in key order, so two names of one file never deadlock.
    std::set<std::string> keys;
    for (const auto& path : paths) {
        const auto named = write_target(path);
        keys.insert("path " + (named ? *named : real_key(path)).string());
        if (auto inode = lock_key(path); inode.starts_with("inode ")) {
            keys.insert(std::move(inode));
        }
    }
    Held held;

    struct Waiting {
        std::atomic<std::size_t>& count;

        explicit Waiting(std::atomic<std::size_t>& c) : count(c) { count.fetch_add(1); }

        Waiting(const Waiting&) = delete;
        Waiting& operator=(const Waiting&) = delete;
        Waiting(Waiting&&) = delete;
        Waiting& operator=(Waiting&&) = delete;

        ~Waiting() { count.fetch_sub(1); }
    };

    {
        const Waiting parked(waiting_);
        for (const auto& k : keys) {
            held.guards.push_back(lock_one(k));
        }
    }
    return held;
}

void PathLocks::release(const std::string& key) {
    const std::scoped_lock lock(mutex_);
    if (const auto it = locks_.find(key); it != locks_.end() && it->second.expired()) {
        locks_.erase(it);
    }
}

std::size_t PathLocks::waiting() const noexcept {
    return waiting_.load();
}

std::size_t PathLocks::size() const {
    const std::scoped_lock lock(mutex_);
    return locks_.size();
}

} // namespace lol::tools
