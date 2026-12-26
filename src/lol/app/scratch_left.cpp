#include "lol/app/scratch_left.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <format>
#include <ranges>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kNamed = 4; // the biggest ones, by name

// The disk space of what is at `path` when it came there at `since` or later. By its ctime: an
// unpacked archive keeps the dates its files had where they were packed.
std::uint64_t space_since(const fs::path& path, std::time_t since) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || st.st_ctime < since) {
        return 0;
    }
    const auto size = static_cast<std::uint64_t>(st.st_blocks) * 512; // POSIX counts in these
    return S_ISDIR(st.st_mode) ? size : size / std::max<std::uint64_t>(st.st_nlink, 1);
}

std::string size_text(std::uint64_t bytes) {
    return bytes < 1'000'000'000 ? std::format("{} MB", bytes / 1'000'000)
                                 : std::format("{:.1f} GB", static_cast<double>(bytes) / 1e9);
}

} // namespace

std::string scratch_left(const fs::path& scratch,
                         std::chrono::system_clock::time_point began,
                         std::uint64_t least,
                         std::chrono::milliseconds patience) {
    const auto since = std::chrono::system_clock::to_time_t(began);
    const auto until = std::chrono::steady_clock::now() + patience;
    const auto late = [until] { return std::chrono::steady_clock::now() >= until; };
    std::vector<std::pair<std::uint64_t, std::string>> found; // by name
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
        for (fs::recursive_directory_iterator in(walk ? it->path() : fs::path(),
                                                 fs::directory_options::skip_permission_denied,
                                                 below),
             last;
             !below && in != last && !late();
             in.increment(below)) {
            size += space_since(in->path(), since);
        }
        total += size;
        found.emplace_back(size, it->path().filename().string());
        if (late()) { // maybe with the last of them, and nobody looks whether it was
            whole = false;
            break;
        }
    }
    if (total < least) {
        return {};
    }
    std::ranges::sort(found, std::ranges::greater{});
    std::string names;
    for (const auto& [size, name] : found | std::views::take(kNamed)) {
        if (size < total / 20) { // next to nothing of it
            break;
        }
        names += std::format("{}{} ({})", names.empty() ? "" : ", ", name, size_text(size));
    }
    return std::format("New on disk since this run began: {}{}, in {}: {}. lol deletes files there "
                       "once they are a week old.",
                       whole ? "" : "at least ",
                       size_text(total),
                       scratch.string(),
                       names);
}

} // namespace lol::app
