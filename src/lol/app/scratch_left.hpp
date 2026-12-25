#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

// What a run left in lol's scratch (07 § Where): a database server fetched for one check, a clone,
// a browser. The daily maintenance takes it once it is a week old; until then it is disk space
// nobody told the user of.
namespace lol::app {

// `Left on disk by this run: 4.3 GB, in ~/.cache/lol/1f2e: mysql (3.9 GB), …` and the command that
// frees it, which names only what was made since `began`, the run's start, down to its last file:
// nothing the user had before, and nothing outside `scratch`. Empty: less than `least` bytes, or no
// such directory. Looks at names, sizes and dates for two seconds at the most.
[[nodiscard]] std::string scratch_left(const std::filesystem::path& scratch,
                                       std::chrono::system_clock::time_point began,
                                       std::uint64_t least = 100'000'000);

} // namespace lol::app
