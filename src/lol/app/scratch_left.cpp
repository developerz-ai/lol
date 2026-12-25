#include "lol/app/scratch_left.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstddef>
#include <format>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kNamed = 4; // the biggest ones, by name
constexpr std::chrono::seconds kPatience{2};

// The disk space of what is at `path` when it was put there at `since` or later. By its ctime: an
// unpacked archive keeps the dates its files had where they were packed.
std::uint64_t space_since(const fs::path& path, std::time_t since) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || st.st_ctime < since) {
        return 0;
    }
    return static_cast<std::uint64_t>(st.st_blocks) * 512; // POSIX counts in these
}

std::string size_text(std::uint64_t bytes) {
    return bytes < 1'000'000'000 ? std::format("{} MB", bytes / 1'000'000)
                                 : std::format("{:.1f} GB", static_cast<double>(bytes) / 1e9);
}

// As one word of a shell line.
std::string quoted(std::string_view path) {
    std::string out = "'";
    for (const char c : path) {
        out += c == '\'' ? std::string_view("'\\''") : std::string_view(&c, 1);
    }
    return out + "'";
}

} // namespace

std::string scratch_left(const fs::path& scratch,
                         std::chrono::system_clock::time_point began,
                         std::uint64_t least) {
    const auto since = std::chrono::system_clock::to_time_t(began);
    const auto until = std::chrono::steady_clock::now() + kPatience;
    std::vector<std::pair<std::uint64_t, fs::path>> found;
    std::uint64_t total = 0;
    bool whole = true;
    std::error_code ec;
    for (fs::directory_iterator it(scratch, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename() == "kept") {
            continue; // the user's files, copied there before something would have deleted them
        }
        auto size = space_since(it->path(), since);
        std::error_code below;
        const bool walk = it->symlink_status(below).type() == fs::file_type::directory;
        for (fs::recursive_directory_iterator
                 in(walk ? it->path() : fs::path(),
                    fs::directory_options::skip_permission_denied,
                    below),
             last;
             !below && in != last;
             in.increment(below)) {
            size += space_since(in->path(), since);
            if (std::chrono::steady_clock::now() > until) {
                whole = false;
                break;
            }
        }
        total += size;
        found.emplace_back(size, it->path());
    }
    if (total < least) {
        return {};
    }
    std::ranges::sort(found, std::ranges::greater{});
    std::string names;
    std::string paths;
    for (std::size_t i = 0; i < std::min(found.size(), kNamed); ++i) {
        const auto& [size, path] = found[i];
        if (size < total / 20) { // next to nothing of it
            break;
        }
        names += std::format(
            "{}{} ({})", names.empty() ? "" : ", ", path.filename().string(), size_text(size));
        paths += " " + quoted(path.string());
    }
    return std::format("Left on disk by this run: {}{}, in {}: {}. lol deletes it when it is a "
                       "week old; to free it now: rm -rf{}",
                       whole ? "" : "at least ",
                       size_text(total),
                       scratch.string(),
                       names,
                       paths);
}

} // namespace lol::app
