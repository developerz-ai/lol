#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

// What a run left in lol's scratch (07 § Where): a database server fetched for one check, a clone,
// a browser. The daily maintenance takes it once it is a week old; until then it is disk space
// nobody told the user of.
namespace lol::app {

// `Left on disk: 4.3 GB of what this run fetched or built, in ~/.cache/lol/1f2e: mysql (3.9 GB) …`
// and the command that frees it. `began`: when the run did. Empty: less than `least` bytes, or no
// such directory. Looks at the names and sizes below `scratch` only, for two seconds at the most.
[[nodiscard]] std::string scratch_left(const std::filesystem::path& scratch,
                                       std::chrono::system_clock::time_point began,
                                       std::uint64_t least = 100'000'000);

} // namespace lol::app
