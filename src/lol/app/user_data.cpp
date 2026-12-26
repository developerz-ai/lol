#include "lol/app/user_data.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <deque>
#include <format>
#include <fstream>
#include <stop_token>
#include <string_view>
#include <system_error>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

bool is_sqlite(const fs::path& file) {
    static constexpr std::array<std::string_view, 5> kNames{
        ".db", ".db3", ".sqlite", ".sqlite3", ".s3db"};
    if (std::ranges::find(kNames, file.extension().string()) == kNames.end()) {
        return false;
    }
    static constexpr std::string_view kHeader{"SQLite format 3\0", 16};
    std::array<char, kHeader.size()> first{};
    std::ifstream in(file, std::ios::binary);
    in.read(first.data(), first.size());
    return in.gcount() == static_cast<std::streamsize>(first.size()) &&
           std::string_view{first.data(), first.size()} == kHeader;
}

// Packages, builds and caches: nobody typed in what they hold. By name, also the hidden ones: an
// app's own data lies in `.data`, `.wrangler` and the like.
bool is_made(std::string_view dir) {
    static constexpr std::array<std::string_view, 28> kMade{
        "node_modules", "venv",        "vendor",     "target",       "__pycache__",   ".git",
        ".hg",          ".jj",         ".svn",       ".claude",      ".venv",         ".tox",
        ".nox",         ".eggs",       ".cache",     ".mypy_cache",  ".pytest_cache", ".ruff_cache",
        ".ccache",      ".gradle",     ".cargo",     ".next",        ".nuxt",         ".turbo",
        ".yarn",        ".pnpm-store", ".dart_tool", ".parcel-cache"};
    return std::ranges::contains(kMade, dir);
}

// How `path` under `root` is now.
DataFile seen(const fs::path& root, const std::string& path) {
    const auto written = [](const struct stat& st) {
        return std::int64_t{st.st_mtim.tv_sec} * 1'000'000'000 + st.st_mtim.tv_nsec;
    };
    DataFile out{.path = path};
    const auto file = (root / path).string();
    struct stat st{};
    if (::stat(file.c_str(), &st) != 0) {
        return out;
    }
    out.size = static_cast<std::uint64_t>(st.st_size);
    out.inode = st.st_ino;
    out.written = written(st);
    // A database that a program has open gets its changes in the file beside it. One that was only
    // read gets that file too, an empty one.
    if (struct stat wal{}; ::stat((file + "-wal").c_str(), &wal) == 0 && wal.st_size > 0) {
        out.written = std::max(out.written, written(wal));
    }
    return out;
}

// Byte for byte, and nothing waits in a `-wal` to go into `file`.
bool same(const fs::path& file, const fs::path& copy, const std::stop_token& stop) {
    std::error_code error;
    if (const auto wal = fs::file_size(file.string() + "-wal", error); !error && wal > 0) {
        return false;
    }
    const auto size = fs::file_size(file, error);
    if (error || size != fs::file_size(copy, error) || error) {
        return false;
    }
    std::ifstream one(file, std::ios::binary);
    std::ifstream other(copy, std::ios::binary);
    std::vector<char> a(std::size_t{64} * 1024);
    std::vector<char> b(a.size());
    for (std::uintmax_t left = size; left > 0;) {
        const auto part = static_cast<std::size_t>(std::min<std::uintmax_t>(left, a.size()));
        if (stop.stop_requested() || !one.read(a.data(), static_cast<std::streamsize>(part)) ||
            !other.read(b.data(), static_cast<std::streamsize>(part)) ||
            !std::equal(a.begin(), a.begin() + static_cast<std::ptrdiff_t>(part), b.begin())) {
            return false;
        }
        left -= part;
    }
    return true;
}

} // namespace

DataFiles data_files(const fs::path& root, std::size_t most) {
    DataFiles out;
    std::deque<fs::path> dirs{root}; // breadth first: what people use is seldom far down
    for (std::size_t entries = 0; !dirs.empty(); dirs.pop_front()) {
        std::error_code error; // a directory that cannot be read holds nothing for lol either
        fs::directory_iterator it(dirs.front(), error);
        for (const fs::directory_iterator end; !error && it != end; it.increment(error)) {
            if (++entries > most) {
                out.whole = false;
                std::ranges::sort(out.files, {}, &DataFile::path);
                return out;
            }
            std::error_code of_entry;
            if (it->is_symlink(of_entry)) {
                continue; // it may lead out of the checkout, or round in a circle
            }
            if (it->is_directory(of_entry)) {
                if (!is_made(it->path().filename().string())) {
                    dirs.push_back(it->path());
                }
            } else if (it->is_regular_file(of_entry) && is_sqlite(it->path())) {
                out.files.push_back(
                    seen(root, it->path().lexically_relative(root).generic_string()));
            }
        }
    }
    std::ranges::sort(out.files, {}, &DataFile::path);
    return out;
}

std::vector<DataChange> data_changed(const DataFiles& before,
                                     const fs::path& root,
                                     const std::map<std::string, std::string>& copies,
                                     const std::stop_token& stop) {
    std::vector<DataChange> out;
    for (const auto& file : before.files) {
        const auto now = seen(root, file.path);
        const auto copy = copies.find(file.path);
        if (now != file && (copy == copies.end() || !same(root / file.path, copy->second, stop))) {
            out.push_back({.path = file.path,
                           .how = now.inode == 0            ? "deleted"
                                  : now.inode != file.inode ? "replaced"
                                                            : "changed"});
        }
    }
    return out;
}

std::string data_rows(const std::vector<DataChange>& changed,
                      const std::map<std::string, std::string>& copies,
                      bool whole) {
    std::string out;
    for (const auto& [path, how] : changed) {
        const auto copy = copies.find(path);
        out += copy == copies.end()
                   ? std::format("{}: {}; no copy\n", path, how)
                   : std::format("{}: {}; as it was: {}\n", path, how, copy->second);
    }
    if (!out.empty() && !whole) {
        out += std::format("not looked at: what lies below the first {} entries\n", kDataEntries);
    }
    return out;
}

} // namespace lol::app
