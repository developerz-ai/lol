#pragma once

#include "lol/config/error.hpp"
#include "lol/config/fd.hpp"
#include "lol/os/places.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <utility>

namespace lol::config {

// Where every session's scratchpad lives (docs/idea/07-storage.md § Where):
// `<tmp>/lol-<uid>/scratchpad`, the machine's /tmp but in tests. Never $TMPDIR: whoever owns that
// directory could swap our entry in it. The uid, because a shared `/tmp/lol` could be made, or
// symlinked, by another user first. Pure: creates nothing.
[[nodiscard]] std::filesystem::path scratchpads_root(const std::filesystem::path& tmp = os::kTmp);

// What every scratchpad of a session starts with: `<hash of lol_dir>-<session>`. The hash,
// because session ids are per lol.db: a second home (a test's, a HOME=… run) must never empty
// this one's, and the daily maintenance of one home sweeps only its own.
[[nodiscard]] std::string scratchpad_name(std::int64_t session,
                                          const std::filesystem::path& lol_dir);

// `root` (`lol-<uid>/scratchpad`) opened, when it and its parent are real directories of this
// user's closed to others; an empty Fd when not (a symlink, another user's, missing).
[[nodiscard]] Fd open_scratchpads(const std::filesystem::path& root);

// One level of remove_dir's walk: the directory open above the one being emptied, the name of
// that one in it, and what is known of the level above. The caller gives the room, so the walk
// allocates nothing: as many levels as it gives, that deep it empties.
struct DirLevel {
    int fd = -1;
    std::size_t skip = 0;    // its first subdirectories that would not go
    std::size_t carried = 0; // what stayed inside them
    std::size_t at = 0;      // the one below, counted among its subdirectories
    std::array<char, 256> name{};
};

// How deep lol's exit and the process guard empty a scratchpad (on the stack, in a signal-safe
// child); the daily sweep goes kSweepDepth deep. What is deeper stays and is counted.
inline constexpr std::size_t kExitDepth = 16;
inline constexpr std::size_t kSweepDepth = 512;

// What statx says of a directory's mount: `mask` has STATX_MNT_ID when `id` is known (Linux 5.8).
struct MountId {
    std::uint32_t mask = 0;
    std::uint64_t id = 0;
};

inline constexpr std::uint32_t kStatxMntId = 0x1000; // STATX_MNT_ID

// The mount of what `fd` is open on, never of a name that could change under a check: nothing
// known when statx fails. The raw syscall: async-signal-safe, and there on musl.
[[nodiscard]] MountId mount_id(int fd) noexcept;

// The proof remove_dir asks of a directory it opened, before it empties it: statx gave its mount
// id, and it is the mount of the one above. No proof (an older kernel, a failed call) is never the
// same mount.
[[nodiscard]] constexpr bool same_mount(const MountId& below, const MountId& above) noexcept {
    return (below.mask & kStatxMntId) != 0 && (above.mask & kStatxMntId) != 0 &&
           below.id == above.id;
}

// Removes the directory `dir` is open on, when it is this user's and on the mount of `at` (a
// directory bind-mounted there is the user's: left whole): its contents through `dir` (each entry
// unlinked, a symlink never followed, a subdirectory on the same mount emptied the same way as deep
// as `walk` has levels), then the name `name` in `at`, only while that name is still that
// directory (same device and inode): a directory moved there in its place is never touched. A
// directory is read again from its start after each pass that removed something, never resumed at
// an offset a removal may have moved. Returns how much stayed: the entries it could not remove,
// and 1 for the directory itself when it stays.
// Async-signal-safe and allocation-free: the process guard runs it in a forked child.
[[nodiscard]] std::size_t
remove_dir(int at, const char* name, int dir, std::span<DirLevel> walk) noexcept;

// A session's scratchpad: the directory for its throwaway scripts and temp files, outside the
// repo. A new one on every open, never reused (a resume too), so nothing that deletes an old one
// can reach it; 0700 at every level; gone with everything in it when the owner goes.
class Scratchpad {
public:
    // `<root>/<name>-XXXXXX/` when `<root>`'s parent (`lol-<uid>`) and `<root>` are real
    // directories of ours (made 0700 when missing, closed to others when open), in a tmp whose
    // every directory up to `/` is root's or ours and is sticky or closed to group and others.
    // Else no scratchpad: the error says why.
    [[nodiscard]] static std::expected<Scratchpad, Error> open(const std::filesystem::path& root,
                                                               const std::string& name);

    Scratchpad(Scratchpad&&) noexcept = default;
    Scratchpad& operator=(Scratchpad&&) = delete;
    Scratchpad(const Scratchpad&) = delete;
    Scratchpad& operator=(const Scratchpad&) = delete;
    ~Scratchpad();

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

    // The directory itself, open since it was made: what tells it from one put at its path.
    [[nodiscard]] int fd() const { return dir_.get(); }

private:
    Scratchpad(Fd root, Fd dir, std::filesystem::path path)
        : root_(std::move(root)), dir_(std::move(dir)), path_(std::move(path)) {}

    Fd root_; // the directory it is made in
    Fd dir_;  // it: what the destructor empties, wherever its name went
    std::filesystem::path path_;
};

} // namespace lol::config
