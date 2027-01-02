#pragma once

// File-system primitives the file tools share: an owned fd, git's binary rule, a mapped view of a
// big file with its line index, the atomic durable write (one file whole, or several, spliced, as
// one), and per-path mutation locks.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace lol::tools {

class UniqueFd {
public:
    UniqueFd() = default;

    explicit UniqueFd(int fd) noexcept : fd_(fd) {}

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

    UniqueFd& operator=(UniqueFd&& other) noexcept;
    ~UniqueFd();

    [[nodiscard]] int get() const noexcept { return fd_; }

    [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }

    [[nodiscard]] int release() noexcept { return std::exchange(fd_, -1); }

    void reset() noexcept;

private:
    int fd_ = -1;
};

// Removes the file at `path` in its destructor, unless keep() was called: it was renamed to where
// it belongs, or is another's to tidy by now.
class TempFile {
public:
    explicit TempFile(std::filesystem::path path) : path_(std::move(path)) {}

    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    TempFile(TempFile&&) = delete;
    TempFile& operator=(TempFile&&) = delete;
    ~TempFile();

    void keep() noexcept { mine_ = false; }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
    bool mine_ = true;
};

// UTF-8's byte order mark at the start of a file: no part of its text.
inline constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";

inline constexpr std::size_t kBinarySniffBytes = 8UZ * 1024;
// Edits of files up to this size are planned in RAM (the whole matching ladder); bigger files take
// exact matches only, found through a MappedFile and written as splices.
inline constexpr std::size_t kInMemoryEditBytes = 5UZ * 1024 * 1024;
// read maps files bigger than this instead of loading them.
inline constexpr std::size_t kMapAboveBytes = 1024UZ * 1024;
// What read_file loads when its caller names no cap (lol's own config and state files).
inline constexpr std::size_t kMaxLoadBytes = 512UZ * 1024 * 1024;

// What stat says about a file's content: when none of it moved, the bytes are taken as unchanged
// (unless the stamp is racy: see racy()).
struct FileStamp {
    std::uint64_t dev = 0;
    std::uint64_t ino = 0;
    std::uint64_t size = 0;
    std::int64_t mtime_ns = 0;
    // Set by the kernel on every change and settable by no one: a rewrite that keeps the size and
    // puts the old mtime back still moves it.
    std::int64_t ctime_ns = 0;

    bool operator==(const FileStamp&) const = default;
};

// nullopt when the path does not exist or is not a regular file.
[[nodiscard]] std::optional<FileStamp> stamp_of(const std::filesystem::path& p);

// A stamp taken less than 2 s after its mtime can hide a second write in the same clock tick
// (git's "racily clean"): its bytes must be hashed again even when the stamp has not moved.
[[nodiscard]] bool racy(const FileStamp& stamp, std::int64_t taken_at_ns) noexcept;
[[nodiscard]] std::int64_t now_ns() noexcept;

// A read-only mapping of a whole file, owned (munmap and close in the destructor). A file truncated
// while it is mapped makes a touch past its new end fault (SIGBUS): every method that touches the
// bytes turns that fault into an error instead of a crash. Scans walk the file in windows and give
// each window's pages back as they go, so scanning a 200 MB file adds about one window to RSS.
class MappedFile {
public:
    [[nodiscard]] static std::expected<MappedFile, std::string>
    open(const std::filesystem::path& p);

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;
    ~MappedFile();

    [[nodiscard]] std::uint64_t size() const noexcept { return size_; }

    [[nodiscard]] const FileStamp& stamp() const noexcept { return stamp_; }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    [[nodiscard]] int fd() const noexcept { return fd_.get(); }

    // Up to out.size() bytes from offset into the caller's buffer (fewer at the end of the file);
    // returns how many. The hot path: a stack buffer, no allocation.
    [[nodiscard]] std::expected<std::size_t, std::string> copy_into(std::uint64_t offset,
                                                                    std::span<char> out) const;
    // The same into a new string, for a one-off (a sniff, an image).
    [[nodiscard]] std::expected<std::string, std::string> copy(std::uint64_t offset,
                                                               std::size_t n) const;
    // The offset of the first `needle` at or after `from`, or npos.
    static constexpr std::uint64_t npos = ~std::uint64_t{0};
    [[nodiscard]] std::expected<std::uint64_t, std::string> find(std::string_view needle,
                                                                 std::uint64_t from) const;

    // Calls visit(window, offset of its first byte) for consecutive windows of [from, to). The
    // visitor reads the window with plain loads, memchr-like scans or memcpy into storage that is
    // already sized: a fault jumps out of it, so it must never be in the middle of growing a
    // container from the window's bytes.
    template <class Visit>
    [[nodiscard]] std::expected<void, std::string>
    scan(std::uint64_t from, std::uint64_t to, Visit&& visit) const {
        return scan_raw(
            from,
            to,
            [](void* self, std::string_view window, std::uint64_t at) {
                (*static_cast<std::remove_reference_t<Visit>*>(self))(window, at);
            },
            &visit);
    }

private:
    MappedFile() = default;
    using RawVisit = void (*)(void*, std::string_view, std::uint64_t);
    [[nodiscard]] std::expected<void, std::string>
    scan_raw(std::uint64_t from, std::uint64_t to, RawVisit visit, void* state) const;
    void unmap() noexcept;
    // Gives the whole pages of [from, to) back (the page cache keeps them).
    void release(std::uint64_t from, std::uint64_t to) const noexcept;

    std::filesystem::path path_;
    UniqueFd fd_;
    const char* data_ = nullptr;
    std::uint64_t size_ = 0;
    FileStamp stamp_{};
};

// The first `n` bytes of a file for judging its conventions (BOM, line endings, first lines)
// without loading it. When they hold no newline (a long first line), the file's first line ending,
// found further on, is appended ("\n" or "\r\n"), so the ending is still known.
[[nodiscard]] std::expected<std::string, std::string> head_of(const MappedFile& file,
                                                              std::size_t n);

// Every kStride-th line start of a file and the hash of its bytes, built in one pass and cached per
// stamp (a few files, newest kept): paging to line N jumps to its checkpoint and scans fewer than
// kStride lines, so a page costs O(page), not O(file).
struct LineIndex {
    static constexpr std::uint64_t kStride = 1024;
    FileStamp stamp{};
    std::uint64_t hash = 0;              // hash_bytes of the whole file
    std::uint64_t lines = 0;             // a last line without '\n' counts
    std::vector<std::uint64_t> starts{}; // starts[i]: offset of line i * kStride + 1
};

// Shared, not unique: the cache and a read paging through it both hold it, and the cache may drop
// it (a newer stamp, eight other files) while the read still uses it.
[[nodiscard]] std::expected<std::shared_ptr<const LineIndex>, std::string>
line_index(const MappedFile& file);

// The 1-based line of a byte offset: a binary search of the checkpoints, then fewer than kStride
// lines scanned.
[[nodiscard]] std::expected<std::uint64_t, std::string>
line_of(const MappedFile& file, const LineIndex& index, std::uint64_t offset);

// The content hash and stamp of a file: loaded and hashed when small, else through its cached
// LineIndex.
struct Digest {
    std::uint64_t hash = 0;
    FileStamp stamp{};
};

[[nodiscard]] std::expected<Digest, std::string> digest_file(const std::filesystem::path& p);

// A file name stem made from an id the model or a server chose (a tool call id): kept as is when it
// is short and only [A-Za-z0-9_-], else "id-<hash>", so it can never name a path outside its dir.
[[nodiscard]] std::string safe_stem(std::string_view id);

// git's buffer_is_binary: a NUL in the first 8 KiB.
[[nodiscard]] bool looks_binary(std::string_view bytes) noexcept;

// The whole file, read with plain read(2) and never more than `max_bytes`: nullopt once the file
// holds more (it may grow after a size check, so the cap holds inside the read loop).
[[nodiscard]] std::expected<std::optional<std::string>, std::string>
read_file_upto(const std::filesystem::path& p, std::size_t max_bytes);
// read_file_upto with "over the cap" as an error that names the cap (512 MiB by default, so no
// load is unbounded).
[[nodiscard]] std::expected<std::string, std::string>
read_file(const std::filesystem::path& p, std::size_t max_bytes = kMaxLoadBytes);

// `p` made absolute with every component resolved as the kernel does: symlinks through realpath
// before a later `..` applies. Components past the first one that does not exist are kept as given
// (a path about to be created); a `..` after such a component is an error, as it is for the kernel.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
resolve_dirs(const std::filesystem::path& p);

// Where a write to `p` lands, resolved as the kernel does: every directory component through
// realpath (symlinks before `..`), then a symlink chain on the last component followed to its final
// name, even when that does not exist yet (a dangling link is written through). The ownership and
// protected-path checks and the write itself all use this one answer.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
write_target(const std::filesystem::path& p);

// Flushes the whole file system `fd` is on, or every one for -1: how a write into a directory that
// cannot be opened is made durable. As the syscalls: 0, or -1 with errno set.
using SyncFs = std::function<int(int fd)>;
[[nodiscard]] int sync_file_system(int fd) noexcept;

// temp file in the same dir (O_EXCL|O_CLOEXEC) → mode of the old file → write → fsync → rename →
// fsync the directory. A symlink chain is written through to its final target (created when the
// link dangles); a file with more than one hard link is refused, unchanged. `sync_fs`: a test's
// own, so a case does not wait for every dirty page on the disk.
[[nodiscard]] std::expected<void, std::string>
write_atomic(const std::filesystem::path& p,
             std::string_view content,
             const SyncFs& sync_fs = sync_file_system);

// The same for what lol itself saves (command output, pages, request bodies): always 0600.
[[nodiscard]] std::expected<void, std::string> write_private(const std::filesystem::path& p,
                                                             std::string_view content);

// `id` as a part of a file's name that still tells whose it is: what is none of [A-Za-z0-9_-]
// becomes `_` (`functions.grep:0` → `functions_grep_0`), and a long one is cut. Two ids may come to
// the same.
[[nodiscard]] std::string readable_stem(std::string_view id);

// A new private file `<root>/<rel_dir>/<stem>-<n><extension>` (n = the first free number from 1)
// holding `content`. Every component of `rel_dir` is created or opened without following symlinks
// (a symlinked one is an error naming it), and the file is created exclusively with mode 0600
// relative to that directory, so nothing outside `root` can be written and no earlier file is
// replaced: agents and sessions share the directory, and some providers number the calls of each
// reply anew. Returns the file's path.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
create_private_unique(const std::filesystem::path& root,
                      const std::filesystem::path& rel_dir,
                      std::string_view stem,
                      std::string_view content,
                      std::string_view extension = ".txt");

// [begin, end) of the source replaced by `with`. Splices are sorted and never overlap.
struct Splice {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::string_view with{};
};

// The old bytes a spliced write copies from: in memory, or read with pread from an open file of
// `size` bytes (a file that shrinks meanwhile is an error, never short content).
struct ByteSource {
    std::string_view bytes{};
    int fd = -1;
    std::uint64_t size = 0;
};

// What a write left on disk: where it landed, the hash of the bytes written, the stamp after the
// rename.
struct Written {
    std::filesystem::path path{};
    std::uint64_t hash = 0;
    std::optional<FileStamp> stamp{};
};

// Files replaced as one, or one file with a splice. stage() streams each new content to a temp file
// beside its target (pread, write, never held whole in RAM); commit() makes them durable, renames
// them all in, and when one rename fails puts back every file it had already replaced (from a hard
// link to the old inode kept until the commit ends) as sweep() does; the error names each that it
// did not. Whatever is still staged when the object dies is removed, so an abandoned batch leaves
// nothing behind.
// A batch killed with its lol cannot tidy: what it makes is recorded in a journal in `journal_dir`
// (lol's scratch), locked while the batch lives, and the next batch or lol's next start sweeps what
// an unlocked journal records.
class FileBatch {
public:
    // Empty: no journal.
    explicit FileBatch(std::filesystem::path journal_dir = {})
        : journal_dir_(std::move(journal_dir)) {}

    FileBatch(const FileBatch&) = delete;
    FileBatch& operator=(const FileBatch&) = delete;
    FileBatch(FileBatch&&) = delete;
    FileBatch& operator=(FileBatch&&) = delete;
    ~FileBatch();

    // Where the batches of a scratch dir keep their journals.
    [[nodiscard]] static std::filesystem::path journals(const std::filesystem::path& scratch) {
        return scratch / "batch";
    }

    // Settles batches that were killed: one that had every file in loses its backups; of any other,
    // each file it replaced gets its old content back if it is still the file, with the bytes, that
    // the batch put there. The two are swapped, and what came out is read again before it is
    // deleted: a save made meanwhile goes back in. A file that stays keeps its old content beside
    // it (".<name>.lol-<8 hex digits>"), as every one does where the file system cannot swap two
    // files (renameat2 with RENAME_EXCHANGE). Not noticed: what a program writes after that second
    // read, through a handle it opened before the swap. Temp files are deleted. A batch still
    // running keeps its journal and its files.
    static void sweep(const std::filesystem::path& journal_dir);

    // `before`: the stamp of `p` taken before its content was read (nullopt: a new file). A
    // codemod over thousands of files stages for seconds; whoever saves one meanwhile keeps it.
    [[nodiscard]] std::expected<void, std::string> stage(const std::filesystem::path& p,
                                                         const ByteSource& source,
                                                         std::span<const Splice> splices,
                                                         const std::optional<FileStamp>& before);
    // The written files in the order they were staged. A file whose stamp moved since stage()
    // (checked right before it is replaced) undoes the batch, and the error names it.
    [[nodiscard]] std::expected<std::vector<Written>, std::string> commit();

private:
    struct Staged {
        std::filesystem::path target;
        std::filesystem::path tmp;
        std::uint64_t hash = 0;
        std::optional<FileStamp> before;
        bool synced = false;
    };

    // The records of a 20,000-file batch at the longest path Linux takes stay under it.
    static constexpr std::size_t kMaxJournalBytes = 256UZ * 1024 * 1024;

    void note(std::string_view records, bool durable = false);
    [[nodiscard]] std::expected<void, std::string> sync() const;

    std::filesystem::path journal_dir_;
    std::filesystem::path journal_path_;
    UniqueFd journal_; // open and locked from the first staged file on
    std::vector<Staged> staged_;
};

// One file, as a batch of one.
[[nodiscard]] std::expected<Written, std::string>
replace_one(const std::filesystem::path& journal_dir,
            const std::filesystem::path& p,
            const ByteSource& source,
            std::span<const Splice> splices,
            const std::optional<FileStamp>& before);

// Parallel edit/write calls to one file serialise and different files run in parallel. A lock
// holds the file's name (stable across a rename that replaces the inode) and, when it exists, its
// inode (shared by every hard link). Entries are dropped when the last holder lets go.
class PathLocks {
public:
    class Guard {
    public:
        Guard(PathLocks& owner, std::string key, std::shared_ptr<std::mutex> m);
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Guard(Guard&&) = delete;
        Guard& operator=(Guard&&) = delete;
        ~Guard();

    private:
        PathLocks& owner_;
        std::string key_;
        std::shared_ptr<std::mutex> mutex_;
        std::unique_lock<std::mutex> lock_;
    };

    // Every guard of one lock(path), released together.
    struct Held {
        std::vector<std::unique_ptr<Guard>> guards;
    };

    [[nodiscard]] Held lock(const std::filesystem::path& path);
    // Every path's locks, taken together in one global key order: two calls that lock
    // overlapping sets never deadlock.
    [[nodiscard]] Held lock_all(std::span<const std::filesystem::path> paths);
    [[nodiscard]] std::size_t size() const;
    // How many calls are inside lock()/lock_all() and do not hold their locks yet (blocked on one
    // another holds): what a test waits for to know a call is parked.
    [[nodiscard]] std::size_t waiting() const noexcept;

private:
    friend class Guard;
    [[nodiscard]] std::unique_ptr<Guard> lock_one(std::string key);
    void release(const std::string& key);

    mutable std::mutex mutex_;
    std::map<std::string, std::weak_ptr<std::mutex>> locks_;
    std::atomic<std::size_t> waiting_{0};
};

// realpath of the deepest existing ancestor + the rest: the identity of a path that may not exist.
[[nodiscard]] std::filesystem::path real_key(const std::filesystem::path& path);

// The lock identity of a path: its device and inode when it exists (hard links share one), else
// its real_key.
[[nodiscard]] std::string lock_key(const std::filesystem::path& path);

} // namespace lol::tools
