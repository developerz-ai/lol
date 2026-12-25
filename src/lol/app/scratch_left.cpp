#include "lol/app/scratch_left.hpp"

#include "lol/agent/commands.hpp"
#include "lol/os/file.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <format>
#include <ranges>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kNamed = 4; // the biggest ones, by name
constexpr std::chrono::seconds kPatience{2};

struct Left {
    fs::path path;
    std::uint64_t size = 0; // of what came at the run's start or later
    bool made = true;       // by the run, all of it: nothing here is older
};

// Takes in what is at `path` itself. By its ctime: an unpacked archive keeps the dates its files
// had where they were packed. Whose it is, by when it was made, which moving it here does not
// change; where that or what is in it is not told, it is not the run's. macOS moves that time back
// along with the file's date, so an unpacked archive is as good as older there.
void count(Left& left, const fs::path& path, std::chrono::system_clock::time_point began) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        left.made = false;
        return;
    }
    const auto born = os::born(path);
    const bool is_new =
        born && std::chrono::seconds(born->tv_sec) + std::chrono::nanoseconds(born->tv_nsec) >=
                    began.time_since_epoch();
    const auto size = static_cast<std::uint64_t>(st.st_blocks) * 512; // POSIX counts in these
    const bool folder = S_ISDIR(st.st_mode);
    if (!folder && st.st_nlink > 1) {
        // One more name of a file, a package store's: this name alone goes, and frees nothing.
        left.size += is_new ? size / st.st_nlink : 0;
        return;
    }
    left.size += st.st_ctime >= std::chrono::system_clock::to_time_t(began) ? size : 0;
    left.made = left.made && is_new && (!folder || ::access(path.c_str(), R_OK | X_OK) == 0);
}

std::string size_text(std::uint64_t bytes) {
    return bytes < 1'000'000'000 ? std::format("{} MB", bytes / 1'000'000)
                                 : std::format("{:.1f} GB", static_cast<double>(bytes) / 1e9);
}

} // namespace

std::string scratch_left(const fs::path& scratch,
                         std::chrono::system_clock::time_point began,
                         std::uint64_t least) {
    const auto until = std::chrono::steady_clock::now() + kPatience;
    std::vector<Left> found;
    std::uint64_t total = 0;
    bool whole = true;
    std::error_code ec;
    for (fs::directory_iterator it(scratch, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename() == "kept") {
            continue; // the user's files, copied there before something would have deleted them
        }
        Left left{.path = it->path()};
        count(left, left.path, began);
        std::error_code below;
        const bool walk = it->symlink_status(below).type() == fs::file_type::directory;
        for (fs::recursive_directory_iterator in(walk ? left.path : fs::path(),
                                                 fs::directory_options::skip_permission_denied,
                                                 below),
             last;
             !below && in != last;
             in.increment(below)) {
            count(left, in->path(), began);
            if (std::chrono::steady_clock::now() > until) {
                whole = false;
                left.made = false; // not looked at whole
                break;
            }
        }
        left.made = left.made && (!walk || !below);
        total += left.size;
        found.push_back(std::move(left));
    }
    if (total < least) {
        return {};
    }
    std::ranges::sort(found, std::ranges::greater{}, &Left::size);
    std::string names;
    std::string paths;
    for (const auto& left : found | std::views::take(kNamed)) {
        if (left.size < total / 20) { // next to nothing of it
            break;
        }
        names += std::format("{}{} ({}{})",
                             names.empty() ? "" : ", ",
                             left.path.filename().string(),
                             size_text(left.size),
                             left.made ? "" : ", with files of an older date");
        paths += left.made ? " " + agent::shell_quote(left.path.string()) : "";
    }
    return std::format("Left on disk by this run: {}{}, in {}: {}. lol deletes the files there "
                       "once they are a week old{}{}",
                       whole ? "" : "at least ",
                       size_text(total),
                       scratch.string(),
                       names,
                       paths.empty() ? "" : "; to free it now: rm -rf",
                       paths);
}

} // namespace lol::app
