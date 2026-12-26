#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

// What a run left in lol's scratch (07 § Where): a database server fetched for one check, a clone,
// a browser. The daily maintenance takes it once it is a week old; until then it is disk space
// nobody told the user of.
namespace lol::app {

// `New on disk since this run began: 4.3 GB, in ~/.cache/lol/1f2e: mysql (3.9 GB), …`. No command
// to delete it: another program may have put something there meanwhile, and what looks new may be
// somebody's only copy. Empty: less than `least` bytes, or no such directory. Looks at names, sizes
// and dates for `patience` at the most; what it did not come to is not in it (`at least 4.3 GB`).
[[nodiscard]] std::string scratch_left(const std::filesystem::path& scratch,
                                       std::chrono::system_clock::time_point began,
                                       std::uint64_t least = 100'000'000,
                                       std::chrono::milliseconds patience = std::chrono::seconds{
                                           2});

} // namespace lol::app
