#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace lol::agent {

// Whole-file read for the small text files the agent layer loads (instructions, commands,
// skills, status.yml). Errors carry the path and the OS reason.
[[nodiscard]] std::expected<std::string, std::string> read_text(const std::filesystem::path& path);

// At most `limit` bytes from the start of a file, and the file's full size: a bounded read for
// content that goes into a prompt.
struct FileHead {
    std::string text;
    std::uintmax_t size = 0;
};

[[nodiscard]] std::expected<FileHead, std::string> read_head(const std::filesystem::path& path,
                                                             std::size_t limit);

// Creates parent dirs, writes to a fresh temp file beside `path` (created exclusively, so a
// planted name or symlink is never followed), renames over it. A replaced file keeps its mode;
// a new one gets 0666 minus the umask (so a umask of 077 keeps spills private).
[[nodiscard]] std::expected<void, std::string> write_text(const std::filesystem::path& path,
                                                          std::string_view content);

// FNV-1a 64: stable across runs and platforms, for dedup and progress fingerprints.
[[nodiscard]] std::uint64_t fnv1a(std::string_view data,
                                  std::uint64_t seed = 14695981039346656037ULL);

} // namespace lol::agent
