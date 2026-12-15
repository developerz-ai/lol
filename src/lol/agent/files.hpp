#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace lol::agent {

// Whole-file read for the small text files the agent layer loads (instructions, commands,
// skills, status.yml). Errors carry the path and the OS reason.
[[nodiscard]] std::expected<std::string, std::string> read_text(const std::filesystem::path& path);

// Creates parent dirs, writes to a temp file beside `path`, renames over it.
[[nodiscard]] std::expected<void, std::string> write_text(const std::filesystem::path& path,
                                                          std::string_view content);

// FNV-1a 64: stable across runs and platforms, for dedup and progress fingerprints.
[[nodiscard]] std::uint64_t fnv1a(std::string_view data,
                                  std::uint64_t seed = 14695981039346656037ULL);

} // namespace lol::agent
