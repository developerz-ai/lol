#include "lol/tools/watch.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <system_error>
#include <utility>

namespace lol::tools {

namespace fs = std::filesystem;

namespace {

std::int64_t ns_of(const timespec& t) {
    constexpr std::int64_t kNs = 1'000'000'000;
    return (static_cast<std::int64_t>(t.tv_sec) * kNs) + t.tv_nsec;
}

// What FileWatch compares: empty when nothing is at `path`.
std::string stamp_text(const fs::path& path, int depth) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        return {};
    }
    if (S_ISREG(st.st_mode)) {
        return std::format("f {} {} {} {} {}",
                           static_cast<std::uint64_t>(st.st_dev),
                           static_cast<std::uint64_t>(st.st_ino),
                           static_cast<std::uint64_t>(st.st_size),
                           ns_of(st.st_mtim),
                           ns_of(st.st_ctim));
    }
    if (!S_ISDIR(st.st_mode)) {
        return "o";
    }
    std::string out = "d";
    if (depth <= 0) {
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
        const auto inner = stamp_text(entry, depth - 1);
        // Length-prefixed: a name or a nested stamp can hold any byte but NUL.
        out += std::format("\n{}:{}:{}:{}", name.size(), name, inner.size(), inner);
    }
    return out;
}

} // namespace

FileWatch::FileWatch(std::vector<Watched> paths) : paths_(std::move(paths)) {
    stamps_.reserve(paths_.size());
    for (const auto& w : paths_) {
        stamps_.push_back(stamp_text(w.path, w.depth));
    }
}

std::vector<fs::path> FileWatch::changed() {
    std::vector<fs::path> out;
    for (std::size_t i = 0; i < paths_.size(); ++i) {
        auto now = stamp_text(paths_[i].path, paths_[i].depth);
        if (now != stamps_[i]) {
            stamps_[i] = std::move(now);
            out.push_back(paths_[i].path);
        }
    }
    return out;
}

} // namespace lol::tools
