#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// The databases of a checkout: what people typed in. Git mostly ignores them, so no diff says that
// a run wrote to one.
namespace lol::app {

struct DataFile {
    std::string path; // from the checkout's root
    std::uint64_t size = 0;
    std::uint64_t inode = 0;  // 0: there is no such file
    std::int64_t written = 0; // ns since the epoch, the later of its own and that of its `-wal`

    friend bool operator==(const DataFile&, const DataFile&) = default;
};

struct DataFiles {
    std::vector<DataFile> files{}; // sorted by path
    bool whole = true;             // false: the checkout has more entries than were looked at

    friend bool operator==(const DataFiles&, const DataFiles&) = default;
};

// How many directory entries a look takes at most: the first request waits for one.
inline constexpr std::size_t kDataEntries = 5'000;

// The SQLite files under `root` by name (`*.db`, `*.sqlite`, …) and first bytes, those near the top
// first. Not those of packages, caches and hidden directories (`node_modules`, `.venv`).
[[nodiscard]] DataFiles data_files(const std::filesystem::path& root,
                                   std::size_t most = kDataEntries);

struct DataChange {
    std::string path;
    std::string_view how; // `changed`, `replaced` (another file is there now) or `deleted`

    friend bool operator==(const DataChange&, const DataChange&) = default;
};

// The files of `before` that are not as they were. One that is new is the run's own, and one that
// is its copy again byte for byte (`copies`: by path) was put back: such a pair is read whole. When
// `stop` is asked for, what it has not read counts as changed.
[[nodiscard]] std::vector<DataChange>
data_changed(const DataFiles& before,
             const std::filesystem::path& root,
             const std::map<std::string, std::string>& copies = {},
             const std::stop_token& stop = {});

// For the judge a row each, `data/todo.db: changed; as it was: <copy>` (`copies`: by path) or
// `…; no copy`, and one more when the files before the run were not all looked at (`whole`). Empty
// when none changed, also then: any text counts as a change of the run (agent::Judging::data).
[[nodiscard]] std::string data_rows(const std::vector<DataChange>& changed,
                                    const std::map<std::string, std::string>& copies = {},
                                    bool whole = true);

} // namespace lol::app
