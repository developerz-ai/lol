#include "lol/tools/watch.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace lol::tools {

namespace fs = std::filesystem;

namespace {

std::int64_t ns_of(const timespec& t) {
    constexpr std::int64_t kNs = 1'000'000'000;
    return (static_cast<std::int64_t>(t.tv_sec) * kNs) + t.tv_nsec;
}

std::string file_stamp(const struct stat& st) {
    return std::format("f {} {} {} {} {}",
                       static_cast<std::uint64_t>(st.st_dev),
                       static_cast<std::uint64_t>(st.st_ino),
                       static_cast<std::uint64_t>(st.st_size),
                       ns_of(st.st_mtim),
                       ns_of(st.st_ctim));
}

struct Walk {
    bool recursive = false;
    bool (*skip)(std::string_view) = nullptr;
    std::size_t left = kWatchedEntries; // entries still counted
};

// What FileWatch compares: empty when nothing is at `path`. `nested`: below the watched path.
std::string stamp_text(const fs::path& path, int depth, bool nested, Walk& walk) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        return {};
    }
    if (S_ISLNK(st.st_mode)) {
        std::error_code ec;
        const auto target = fs::read_symlink(path, ec);
        struct stat to{};
        if (::stat(path.c_str(), &to) != 0) {
            return std::format("l {}", target.string()); // dangling
        }
        if (nested && walk.recursive && S_ISDIR(to.st_mode)) {
            return std::format("l {}", target.string()); // a recursive walk does not enter it
        }
        st = to;
    }
    if (S_ISREG(st.st_mode)) {
        return file_stamp(st);
    }
    if (!S_ISDIR(st.st_mode)) {
        return "o";
    }
    std::string out = "d";
    if (depth <= 0 && !walk.recursive) {
        return out;
    }
    std::vector<fs::path> entries;
    std::error_code ec;
    for (auto it = fs::directory_iterator(path, ec); !ec && it != fs::directory_iterator();
         it.increment(ec)) {
        entries.push_back(it->path());
    }
    if (ec) {
        // Unreadable: a stamp of its own, so that becoming readable again is a change.
        return std::format("d! {}", ec.value());
    }
    std::ranges::sort(entries);
    for (const auto& entry : entries) {
        const auto name = entry.filename().string();
        if (walk.skip != nullptr && walk.skip(name)) {
            std::error_code dir_ec;
            if (fs::is_directory(entry, dir_ec)) {
                continue; // never entered by the reader: it costs nothing of the bound
            }
        }
        if (walk.left == 0) {
            out += "\n+"; // the rest is not looked at
            break;
        }
        --walk.left;
        const auto inner = stamp_text(entry, depth - 1, true, walk);
        // Length-prefixed: a name or a nested stamp can hold any byte but NUL.
        out += std::format("\n{}:{}:{}:{}", name.size(), name, inner.size(), inner);
    }
    return out;
}

std::string stamp_of(const Watched& w) {
    Walk walk{.recursive = w.recursive, .skip = w.skip};
    return stamp_text(w.path, w.depth, false, walk);
}

} // namespace

// Equal to no stamp: a path added by extend() is a change at the next look.
constexpr std::string_view kUnseen = "\x01unseen";

FileWatch::FileWatch(std::vector<Watched> paths) : paths_(std::move(paths)) {
    stamps_.reserve(paths_.size());
    for (const auto& w : paths_) {
        stamps_.push_back(stamp_of(w));
    }
}

std::vector<fs::path> FileWatch::changed() {
    std::vector<fs::path> out;
    for (std::size_t i = 0; i < paths_.size(); ++i) {
        auto now = stamp_of(paths_[i]);
        if (now != stamps_[i]) {
            stamps_[i] = std::move(now);
            out.push_back(paths_[i].path);
        }
    }
    return out;
}

const Watched* FileWatch::find(const fs::path& path) const {
    const auto it = std::ranges::find(paths_, path, &Watched::path);
    return it == paths_.end() ? nullptr : &*it;
}

void FileWatch::extend(std::span<const Watched> more) {
    std::unordered_set<std::string> watched; // a set: thousands of paths cost no pairwise compare
    for (const auto& w : paths_) {
        watched.insert(w.path.string());
    }
    for (const auto& w : more) {
        if (watched.insert(w.path.string()).second) {
            paths_.push_back(w);
            stamps_.emplace_back(kUnseen);
        }
    }
}

} // namespace lol::tools
