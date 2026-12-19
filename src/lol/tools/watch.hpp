#pragma once

// Sees edits of files lol loaded once (instructions, commands, roles, skills, MCP and lol's own
// config) by stat at fixed points: no thread, no inotify (docs/idea/08 § When a change takes
// effect).

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

// One path a FileWatch looks at. `depth`: how many levels of a directory's entries its stamp
// covers; 0 = the path alone (is it there, and a file's stamp). `recursive`: every level, as a
// recursive walk reads it (std::filesystem::recursive_directory_iterator): a link to a directory
// below the path is not entered, its target named instead. `skip`: directories below the path
// a reader never enters (a glob's walk skips `.git`), left out before they count. `root`: the
// tree a reader of the file accepted it under; the watch does not use it, it carries it.
struct Watched {
    std::filesystem::path path;
    int depth = 0;
    bool recursive = false;
    bool (*skip)(std::string_view dir_name) = nullptr;
    std::filesystem::path root{};

    friend bool operator==(const Watched&, const Watched&) = default;
};

// At most this many entries count toward one watched path's stamp: a tree that big is no
// commands or skills dir, and a look must stay cheap.
inline constexpr std::size_t kWatchedEntries = 4096;

// A file's stamp is what stat says of its content (FileStamp: device, inode, size, mtime, ctime);
// a directory's is its entries' names and stamps, `depth` levels down (or all, `recursive`). The
// baseline is taken at construction. One thread at a time.
class FileWatch {
public:
    FileWatch() = default;
    explicit FileWatch(std::vector<Watched> paths);

    // The watched paths that appeared, vanished or changed since the last call (or construction),
    // in the order given. Each change is reported once, a path watched twice once.
    [[nodiscard]] std::vector<std::filesystem::path> changed();

    [[nodiscard]] std::span<const Watched> paths() const { return paths_; }

    // The entry of a path changed() named; null when it is not watched.
    [[nodiscard]] const Watched* find(const std::filesystem::path& path) const;

    // The paths of the latest read (stamp, then read), in its order: the watch becomes exactly
    // them. One kept with the same settings keeps its stamp, taken before that read. One new, or
    // kept with other settings (a glob's depth, a root), has no baseline: the next changed()
    // reports it once, and whoever reads reads it again. One the read no longer names is dropped.
    void set(std::span<const Watched> latest);

private:
    std::vector<Watched> paths_;
    std::vector<std::string> stamps_;
};

} // namespace lol::tools
