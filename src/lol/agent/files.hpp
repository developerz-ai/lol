#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace lol::agent {

// At most `limit` bytes from the start of a file, and the file's full size: a bounded read for
// content that goes into a prompt.
struct FileHead {
    std::string text;
    std::uintmax_t size = 0;
};

// Why a contained read did not happen: no such regular file, it resolves outside the root, or
// the OS failed. `message` names the path and the reason.
struct ContainedError {
    enum class Kind : std::uint8_t { missing, outside, io };
    Kind kind = Kind::io;
    std::string message;
};

// The head of a file that must live under `root`: opened once (following symlinks), its real
// path checked from the open descriptor, and read from that same descriptor, so a path swapped
// after the check cannot leak anything from outside `root`.
[[nodiscard]] std::expected<FileHead, ContainedError> read_head_inside(
    const std::filesystem::path& root, const std::filesystem::path& rel, std::size_t limit);

// A new private file `<root>/<rel_dir>/<stem>-<n>.txt` (n = the first free number from 1) holding
// `text`. Every component of `rel_dir` is created or opened without following symlinks (a
// symlinked one is an error naming it), and the file is created exclusively with mode 0600
// relative to that directory, so nothing outside `root` can be written and no earlier file is
// replaced. Returns the file's path.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
create_private_unique(const std::filesystem::path& root,
                      const std::filesystem::path& rel_dir,
                      std::string_view stem,
                      std::string_view text);

// `s` without the leading and trailing characters that are in `chars`.
[[nodiscard]] std::string_view trim_chars(std::string_view s, std::string_view chars);
// The same without the blanks and the line ends around it.
[[nodiscard]] std::string_view trim(std::string_view s);
// The next `sep`-separated piece of `rest`, which moves past it; views into the caller's text.
[[nodiscard]] std::string_view next_piece(std::string_view& rest, char sep);

// FNV-1a 64: stable across runs and platforms, for dedup and progress fingerprints.
[[nodiscard]] std::uint64_t fnv1a(std::string_view data,
                                  std::uint64_t seed = 14695981039346656037ULL);
// A number into a running hash of it.
[[nodiscard]] std::uint64_t mix(std::uint64_t value, std::uint64_t hash);

// What a path holds, for change detection: a regular file's content, a symlink's target text
// (never followed), another kind by its type; 0 = gone. The file is opened without following a
// link or blocking (a pipe swapped in is told by its type, never read), checked and hashed
// through that one descriptor, in chunks.
[[nodiscard]] std::uint64_t entry_fingerprint(const std::filesystem::path& path);

} // namespace lol::agent
