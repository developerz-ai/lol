#pragma once

#include "lol/app/user_data.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

// Copies of the checkout's databases from before a run changed anything. Git protects the rest of
// the user's work; these it mostly does not have (decision 010).
namespace lol::app {

struct DataCopy {
    std::string path;           // from the checkout's root
    std::filesystem::path copy; // empty: there is none ...
    std::string why_not{};      // ... for this reason

    friend bool operator==(const DataCopy&, const DataCopy&) = default;
};

struct DataCaps {
    std::uintmax_t file = std::uintmax_t{100} << 20U;
    std::uintmax_t all = std::uintmax_t{500} << 20U;
    std::uintmax_t kept = std::uintmax_t{2} << 30U; // of all runs
    std::uintmax_t free = std::uintmax_t{1} << 30U; // stays so on the disk, for the run's builds
    std::chrono::milliseconds wait{1000};           // for a program that writes to it just now
};

// Copies each of `paths`, files under `root`, into a new directory under `under` (`~/.lol/data`),
// which is made when there is something to copy; the oldest of ended runs make room for them.
// Blocks for as long as the disk takes. Taken once a run, before its first change, and stored with
// it: a run that goes on after a stop keeps these.
[[nodiscard]] std::vector<DataCopy> copy_data(const std::filesystem::path& under,
                                              const std::filesystem::path& root,
                                              const std::vector<std::string>& paths,
                                              const DataCaps& caps = {},
                                              const std::stop_token& stop = {});

struct DataBefore {
    DataFiles files;
    std::vector<DataCopy> copies; // of all of them, also of those git tracks
};

// The databases under `root` and their copies, on `pool`, so that nothing else waits for the disk.
// An Esc in the middle leaves no copy and goes on to whoever awaits this.
[[nodiscard]] boost::asio::awaitable<DataBefore> data_before(boost::asio::any_io_executor pool,
                                                             std::filesystem::path under,
                                                             std::filesystem::path root);

// The databases that are not as they were `before` the run (nullopt: nobody looked), and what the
// judge is told of them (data_rows). On `pool`: one that was written to is read whole when it may
// be its copy again. An Esc ends that and goes on to whoever awaits this.
[[nodiscard]] boost::asio::awaitable<std::vector<DataChange>>
data_changed_since(boost::asio::any_io_executor pool,
                   std::optional<DataFiles> before,
                   std::vector<DataCopy> copies,
                   std::filesystem::path root);
[[nodiscard]] boost::asio::awaitable<std::string> data_rows_since(boost::asio::any_io_executor pool,
                                                                  std::optional<DataFiles> before,
                                                                  std::vector<DataCopy> copies,
                                                                  std::filesystem::path root);

// This lol works on their run, and kDataKept counts from now.
void keep_copies(const std::filesystem::path& under, const std::vector<DataCopy>& copies);

// The copies of the files in `changed`, or why there is none. `over`: the run will not go on, so
// those of the other files are deleted; these stay for kDataKept.
[[nodiscard]] std::vector<DataCopy> settle(const std::filesystem::path& under,
                                           const std::vector<DataCopy>& copies,
                                           const std::vector<std::string>& changed,
                                           bool over);

// For the report: `As it was before: <path>`, of several files the directory they are in, and a
// line for each that has no copy. Empty for none.
[[nodiscard]] std::string copies_text(const std::vector<DataCopy>& told);

inline constexpr std::chrono::days kDataKept{7};

// Where they are, under `~/.lol`.
[[nodiscard]] inline std::filesystem::path data_copies_dir(const std::filesystem::path& lol_dir) {
    return lol_dir / "data";
}

// Deletes the copies under `under` that are older than that, then the oldest until all of them
// take no more than `most` bytes; never those of a run that a living lol has not ended.
void prune_data_copies(const std::filesystem::path& under,
                       std::filesystem::file_time_type now,
                       std::uintmax_t most = DataCaps{}.kept);

} // namespace lol::app
